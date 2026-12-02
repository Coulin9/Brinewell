#!/usr/bin/env python3
"""Build an offline Steam graphics index from PCGamingWiki's MediaWiki API."""
import argparse
import datetime as dt
import email.utils
import gzip
import hashlib
import http.client
import json
import tempfile
import os
from pathlib import Path
import re
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
import zlib

ENDPOINT = 'https://www.pcgamingwiki.com/w/api.php'
USER_AGENT = 'Brinewell/1.0 (+https://github.com/Coulin9/Brinewell)'
ANNOTATIONS = {'note', 'ref', 'refcheck', 'refurl', 'cn', 'citation needed'}
TARGETS = {'infobox game', 'infobox game/row/date', 'api'}
D3D = re.compile(r'(?<![a-z0-9.])(?:(?:dx|d3d|direct3d|directx)\s*)?([1-9]|1[0-2])(?:\.[0-9]+)?(?:ex|c)?(?![a-z0-9.])', re.I)
MONTHS = ['january', 'february', 'march', 'april', 'may', 'june', 'july', 'august', 'september', 'october', 'november', 'december']


def normalize(value):
    return ' '.join(value.replace('_', ' ').lower().split())


def mask(text):
    # An unclosed comment or non-self-closing tag masks the remainder.
    pattern = re.compile(r'<!--|<(ref|nowiki)(?!\w)', re.I)
    result, pos = [], 0
    while match := pattern.search(text, pos):
        result.append(text[pos:match.start()])
        if match.group(1) is None:
            end = text.find('-->', match.end())
            pos = len(text) if end < 0 else end + 3
        else:
            end = text.find('>', match.end())
            if end < 0:
                result.append(text[match.start():])
                return ''.join(result)
            pos = end + 1
            if text[end - 1] != '/':
                close = re.search(r'</' + match.group(1) + r'\s*>', text[pos:], re.I | re.ASCII)
                pos = len(text) if close is None else pos + close.end()
        result.append(' ')
    result.append(text[pos:])
    return ''.join(result)


def split_outer(text, separator, maxsplit=None):
    parts, start, i, braces, links = [], 0, 0, 0, 0
    while i < len(text):
        pair = text[i:i + 2]
        if pair == '{{':
            braces += 1
        elif pair == '}}' and braces:
            braces -= 1
        elif pair == '[[':
            links += 1
        elif pair == ']]' and links:
            links -= 1
        else:
            if text[i] == separator and not braces and not links and (maxsplit is None or len(parts) < maxsplit):
                parts.append(text[start:i])
                start = i + 1
            i += 1
            continue
        i += 2
    parts.append(text[start:])
    return parts


def templates(text):
    spans, stack, depth, i = [], [], 0, 0
    while i + 1 < len(text):
        pair = text[i:i + 2]
        if pair == '{{':
            depth += 1
            if depth <= 64:
                end = i + 2
                while end < len(text) and text[end] not in '|{}':
                    end += 1
                name = normalize(text[i + 2:end])
                opaque = bool(stack and stack[-1][1]) or name in ANNOTATIONS
                span = None
                if not opaque and name in TARGETS:
                    span = len(spans)
                    spans.append([i + 2, None])
                stack.append((span, opaque))
            i += 2
        elif pair == '}}' and depth:
            if depth <= 64:
                span, _ = stack.pop()
                if span is not None:
                    spans[span][1] = i
            depth -= 1
            i += 2
        else:
            i += 1
    for start, end in spans:
        if end is None:
            continue
        parts = split_outer(text[start:end], '|')
        params, positional = {}, []
        for part in parts[1:]:
            pair = split_outer(part, '=', 1)
            if len(pair) == 2:
                params[normalize(pair[0])] = pair[1]
            else:
                positional.append(part.strip())
        yield normalize(parts[0]), params, positional


def without_templates(value):
    output, depth, i = [], 0, 0
    while i < len(value):
        pair = value[i:i + 2]
        if pair == '{{':
            depth += 1
            i += 2
        elif pair == '}}' and depth:
            depth -= 1
            if not depth:
                output.append(' ')
            i += 2
        else:
            if not depth:
                output.append(value[i])
            i += 1
    return ''.join(output)


def parse_date(raw):
    value = without_templates(raw).strip()
    iso = re.fullmatch(r'([0-9]{4})-([0-9]{2})-([0-9]{2})', value)
    words = value.lower().replace(',', ' ').split()
    year, month, day = 0, 0, 0
    try:
        if iso:
            year, month, day = map(int, iso.groups())
            if not 1 <= month <= 12 or not 1 <= day <= 31:
                return None
        elif len(words) == 1 and len(words[0]) == 4:
            year = int(words[0])
        elif len(words) in (2, 3) and words[0] in MONTHS and len(words[-1]) == 4:
            year, month = int(words[-1]), MONTHS.index(words[0]) + 1
            if len(words) == 3:
                day = int(words[1])
                if not 1 <= day <= 31:
                    return None
        if year <= 0:
            return None
        if day:
            dt.date(year, month, day)
        return year, month, day
    except ValueError:
        return None


def parse_page(page_id, title, wikitext):
    ids, dates, majors = set(), [], set()
    vulkan = opengl = False
    for name, params, _ in templates(mask(wikitext)):
        if name == 'infobox game':
            for token in re.split(r'[\s,]+', without_templates(params.get('steam appid', ''))):
                if re.fullmatch(r'[1-9][0-9]*', token) and int(token) <= 0xffffffff:
                    ids.add(int(token))
            for row_name, _, positional in templates(params.get('release dates', '')):
                if row_name == 'infobox game/row/date' and len(positional) >= 2 and normalize(positional[0]) in ('windows', 'microsoft windows'):
                    date = parse_date(positional[1])
                    if date:
                        dates.append(date)
        elif name == 'api':
            majors.update(int(match.group(1)) for match in D3D.finditer(without_templates(params.get('direct3d versions', ''))))
            def present(key):
                value = normalize(without_templates(params.get(key, '')))
                return bool(value) and value not in ('false', 'no', 'none', 'unknown', 'n/a')
            vulkan |= present('vulkan versions')
            opengl |= present('opengl versions')
    backend = 'neptune' if majors & {11, 12} else 'mullion' if 10 in majors else 'venus'
    return {'pageID': page_id, 'title': title, 'appIDs': sorted(ids), 'windowsReleaseDate': min(dates) if dates else None, 'direct3DMajors': sorted(majors), 'hasVulkan': vulkan, 'hasOpenGL': opengl, 'backend': backend}


def candidate_key(candidate):
    date = candidate['windowsReleaseDate']
    return (date is not None, tuple(date or (0, 0, 0)), {'venus': 0, 'mullion': 1, 'neptune': 2}[candidate['backend']], -candidate['pageID'])


def make_output(candidates):
    result = {'schemaVersion': 1, 'generatedAt': dt.datetime.now(dt.timezone.utc).isoformat(), 'source': 'PCGamingWiki', 'neptune': [], 'mullion': [], 'venus': []}
    for app_id, candidate in candidates.items():
        result[candidate['backend']].append(int(app_id))
    for backend in ('neptune', 'mullion', 'venus'):
        result[backend].sort()
    return result


def atomic_json(path, data):
    path = Path(path)
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(mode='w', encoding='utf-8', dir=path.parent,
                                         prefix=f'.{path.name}.', suffix='.tmp', delete=False) as stream:
            temporary = stream.name
            json.dump(data, stream, separators=(',', ':'), ensure_ascii=False)
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(temporary, path)
    finally:
        if temporary is not None and os.path.exists(temporary):
            os.unlink(temporary)


class Client:
    def __init__(self, proxy=None):
        self.opener = urllib.request.build_opener(urllib.request.ProxyHandler({'http': proxy, 'https': proxy}) if proxy else urllib.request.ProxyHandler())
        self.last_request = 0

    def query(self, params):
        params = dict(params, action='query', format='json', formatversion='2')
        body = urllib.parse.urlencode(params).encode('utf-8')
        headers = {'User-Agent': USER_AGENT, 'Content-Type': 'application/x-www-form-urlencoded'}
        for attempt in range(8):
            time.sleep(max(0, 1.21 - (time.monotonic() - self.last_request)))
            self.last_request = time.monotonic()
            try:
                request = urllib.request.Request(ENDPOINT, data=body, headers=headers)
                with self.opener.open(request, timeout=60) as response:
                    result = json.load(response)
                if 'error' in result:
                    raise RuntimeError('MediaWiki API error: ' + str(result['error']))
                return result
            except (urllib.error.HTTPError, urllib.error.URLError, http.client.HTTPException, OSError) as error:
                if isinstance(error, urllib.error.HTTPError) and error.code != 429 and not 500 <= error.code <= 599:
                    raise
                if attempt == 7:
                    raise
                delay = min(120, 2 ** attempt)
                if isinstance(error, urllib.error.HTTPError) and error.headers.get('Retry-After'):
                    retry = error.headers['Retry-After']
                    try:
                        delay = max(delay, float(retry))
                    except ValueError:
                        parsed = email.utils.parsedate_to_datetime(retry)
                        delay = max(delay, (parsed - dt.datetime.now(dt.timezone.utc)).total_seconds())
                print(f'Request failed ({error}); retrying in {delay:.1f}s', file=sys.stderr, flush=True)
                time.sleep(delay)


def parse_timestamp(value):
    timestamp = dt.datetime.fromisoformat(value.replace('Z', '+00:00'))
    if timestamp.tzinfo is None:
        raise ValueError('timestamp has no timezone')
    return timestamp.astimezone(dt.timezone.utc)


def atomic_bytes(path, raw):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, temporary = tempfile.mkstemp(prefix='.' + path.name + '.', dir=path.parent)
    try:
        with os.fdopen(fd, 'wb') as stream:
            stream.write(raw)
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(temporary, path)
    finally:
        if os.path.exists(temporary):
            os.unlink(temporary)


def encode_json(data):
    return json.dumps(data, separators=(',', ':'), ensure_ascii=False).encode('utf-8')


def page_record(candidate):
    date = candidate['windowsReleaseDate']
    date = '%04d-%02d-%02d' % tuple(date) if date else None
    tier = ('neptune', 'mullion', 'venus').index(candidate['backend'])
    return {'title': candidate['title'], 'entries': [[appid, date, tier] for appid in candidate['appIDs']]}


def rank_pages(pages):
    candidates = {}
    for page_id, page in pages.items():
        for appid, date, tier in page['entries']:
            candidate = {'pageID': int(page_id), 'title': page['title'],
                         'windowsReleaseDate': tuple(map(int, date.split('-'))) if date else None,
                         'backend': ('neptune', 'mullion', 'venus')[tier]}
            previous = candidates.get(appid)
            if previous is None or candidate_key(candidate) > candidate_key(previous):
                candidates[appid] = candidate
    return candidates


def load_provenance(path, raw, data):
    if not path:
        return None
    try:
        with gzip.open(path, 'rt', encoding='utf-8') as stream:
            state = json.load(stream)
        if (state['schemaVersion'] != 1 or state['generatedAt'] != data['generatedAt'] or
                state['indexSha256'] != hashlib.sha256(raw).hexdigest() or not isinstance(state['pages'], dict)):
            raise ValueError('metadata mismatch')
        # Reject corrupt page records rather than trusting an incomplete ranking.
        for page_id, page in state['pages'].items():
            if int(page_id) <= 0 or not isinstance(page['title'], str) or not page['entries']:
                raise ValueError('invalid page record')
            for appid, date, tier in page['entries']:
                if type(appid) is not int or not 1 <= appid <= 0xffffffff or type(tier) is not int or tier not in (0, 1, 2):
                    raise ValueError('invalid entry')
                if date is not None and (not isinstance(date, str) or not re.fullmatch(r'\d{4}-\d{2}-\d{2}', date)):
                    raise ValueError('invalid date')
        ranked = make_output(rank_pages(state['pages']))
        if any(ranked[tier] != data[tier] for tier in ('neptune', 'mullion', 'venus')):
            raise ValueError('page rankings do not match base index')
        return state['pages']
    except (OSError, ValueError, TypeError, KeyError, AttributeError, EOFError, zlib.error) as error:
        print(f'Provenance cache unavailable ({error})', flush=True)
        return None


def write_provenance(path, raw, generated, pages):
    if path:
        state = {'schemaVersion': 1, 'generatedAt': generated,
                 'indexSha256': hashlib.sha256(raw).hexdigest(), 'pages': pages}
        atomic_bytes(path, gzip.compress(encode_json(state)))


def probe_retention(client):
    result = client.query({'list': 'recentchanges', 'rcnamespace': 0, 'rctype': 'edit|new|log',
                           'rcdir': 'newer', 'rclimit': 1, 'rcprop': 'timestamp', 'curtimestamp': 1})
    try:
        server_time = result.get('curtimestamp')
        if not server_time:
            raise ValueError('missing curtimestamp')
        try:
            now = parse_timestamp(server_time)
        except (ValueError, TypeError, AttributeError) as error:
            raise ValueError(f'invalid curtimestamp: {error}') from error
        changes = result.get('query', {}).get('recentchanges')
        if not isinstance(changes, list) or not changes:
            raise ValueError('recentchanges retention list is empty or missing')
        try:
            oldest = parse_timestamp(changes[0]['timestamp'])
        except (ValueError, TypeError, AttributeError, KeyError, IndexError) as error:
            raise ValueError(f'invalid oldest recentchanges timestamp: {error}') from error
        return server_time, now, oldest
    except ValueError as error:
        print(f'Retention probe failed ({error}); falling back to full scan', flush=True)
        return None


def fetch_pages(client, ids, membership, titles=None):
    pages = {}
    requests = [('pageids', ids), ('titles', titles or [])]
    for field, values in requests:
        for start in range(0, len(values), 50):
            params = {field: '|'.join(map(str, values[start:start + 50])),
                      'prop': 'revisions|templates' if membership else 'revisions',
                      'rvprop': 'content', 'rvslots': 'main'}
            if membership:
                params.update({'tltemplates': 'Template:API', 'tllimit': 'max'})
            batch = {}
            while True:
                result = client.query(params)
                for page in result['query']['pages']:
                    page_id = page.get('pageid', page.get('title'))
                    merged = batch.setdefault(page_id, {})
                    for key, value in page.items():
                        if key in ('revisions', 'templates'):
                            merged.setdefault(key, []).extend(value)
                        else:
                            merged[key] = value
                continuation = result.get('continue')
                if not continuation:
                    break
                params.update(continuation)
            for page_id, page in batch.items():
                if page.get('missing') is not None or page.get('ns') != 0 or (membership and not any(normalize(item.get('title', '')) == 'template:api' for item in page.get('templates', []))):
                    continue
                revisions = page.get('revisions', [])
                if not revisions:
                    continue
                content = revisions[0].get('slots', {}).get('main', {}).get('content')
                if content is None:
                    raise RuntimeError(f'Missing revision content for page {page_id}')
                candidate = parse_page(page_id, page.get('title', ''), content)
                if candidate['appIDs']:
                    pages[str(page_id)] = page_record(candidate)
    return pages


def incremental(args, client):
    base = Path(args.base_index or args.output)
    try:
        raw = base.read_bytes()
        data = json.loads(raw)
        if type(data.get('schemaVersion')) is not int or data['schemaVersion'] != 1:
            raise ValueError('expected schemaVersion 1')
        generated = parse_timestamp(data['generatedAt'])
        tiers = {}
        for tier in ('neptune', 'mullion', 'venus'):
            values = data[tier]
            if not isinstance(values, list) or any(type(x) is not int or not 1 <= x <= 0xffffffff for x in values):
                raise ValueError(f'invalid {tier} AppIDs')
            if values != sorted(set(values)) or any(x in tiers for x in values):
                raise ValueError('AppIDs must be sorted and disjoint')
            tiers.update((x, tier) for x in values)
        if not tiers or not isinstance(data.get('source'), str) or not data['source'] or len(raw) >= 20_000_000:
            raise ValueError('empty or invalid index')
    except (OSError, ValueError, TypeError, KeyError, AttributeError) as error:
        print(f'Invalid or missing base index ({error}); falling back to full scan', flush=True)
        return False

    probe = probe_retention(client)
    if probe is None:
        return False
    server_time, now, oldest = probe
    since = generated - dt.timedelta(seconds=60)
    if generated > now:
        print('Base index timestamp is in the future; falling back to full scan', flush=True)
        return False
    if since < oldest:
        print('Base index is older than recentchanges retention; falling back to full scan', flush=True)
        return False
    pages = load_provenance(getattr(args, 'state_file', None), raw, data)
    original_pages = pages
    params = {'list': 'recentchanges', 'rcnamespace': 0, 'rctype': 'edit|new|log', 'rcdir': 'newer',
              'rclimit': 500, 'rcprop': 'ids|title|timestamp|type|loginfo',
              'rcstart': since.isoformat().replace('+00:00', 'Z')}
    ids, titles = set(), set()
    changes_seen = 0
    while True:
        result = client.query(params)
        for change in result['query']['recentchanges']:
            changes_seen += 1
            page_id = change.get('pageid', 0)
            kind = change.get('type', 'edit')
            if pages is None and kind != 'new':
                print('Edit or log event without provenance; falling back to full scan', flush=True)
                return False
            if isinstance(page_id, int) and page_id > 0:
                ids.add(page_id)
            if kind == 'log':
                title = change.get('title')
                target = (change.get('logparams') or {}).get('target_title')
                if change.get('logtype') == 'move':
                    if not target and not page_id:
                        print('Ambiguous move event; falling back to full scan', flush=True)
                        return False
                    titles.update(t for t in (title, target) if isinstance(t, str) and t)
                elif not page_id and isinstance(title, str) and title:
                    titles.add(title)
            if args.max_pages is not None and changes_seen >= args.max_pages:
                break
        continuation = result.get('continue')
        if not continuation or (args.max_pages is not None and changes_seen >= args.max_pages):
            break
        params.update(continuation)
    params = {'list': 'logevents', 'letype': 'move', 'ledir': 'newer',
              'lestart': since.isoformat().replace('+00:00', 'Z'),
              'leprop': 'ids|title|timestamp|type|details', 'lelimit': 500}
    while True:
        result = client.query(params)
        for event in result['query']['logevents']:
            details = event.get('params') or {}
            source_ns = event.get('ns')
            target_ns = details.get('target_ns')
            if type(source_ns) is int and source_ns != 0 and type(target_ns) is int and target_ns != 0:
                continue
            if args.max_pages is not None and changes_seen >= args.max_pages:
                continue
            changes_seen += 1
            title, target = event.get('title'), details.get('target_title')
            if (not isinstance(title, str) or not title.strip() or
                    not isinstance(target, str) or not target.strip() or '|' in title or '|' in target):
                print('Ambiguous move event; falling back to full scan', flush=True)
                return False
            if pages is None:
                print('Move event without provenance; falling back to full scan', flush=True)
                return False
            titles.update((title, target))
            page_id = event.get('pageid', 0)
            if isinstance(page_id, int) and page_id > 0:
                ids.add(page_id)
        continuation = result.get('continue')
        if not continuation:
            break
        params.update(continuation)
    if pages is not None:
        ids.update(int(key) for key, value in pages.items() if value['title'] in titles)
    fetched = fetch_pages(client, sorted(ids), True, sorted(titles))
    if pages is not None:
        live_titles = {page['title'] for page in fetched.values()}
        pages = {key: value for key, value in pages.items()
                 if int(key) not in ids and value['title'] not in titles and value['title'] not in live_titles}
        pages.update(fetched)
        ranked = rank_pages(pages)
        new_tiers = {appid: candidate['backend'] for appid, candidate in ranked.items()}
    else:
        new_tiers = dict(tiers)
        for page in fetched.values():
            for appid, _, tier_index in page['entries']:
                tier = ('neptune', 'mullion', 'venus')[tier_index]
                if appid in tiers and tiers[appid] != tier:
                    print(f'Existing AppID {appid} tier changed without provenance cache; falling back to full scan', flush=True)
                    return False
        for appid, candidate in rank_pages(fetched).items():
            new_tiers[appid] = candidate['backend']
    if new_tiers == tiers:
        print(f'{len(ids)} changed pages; index is already up to date', flush=True)
        if not args.dry_run:
            if Path(args.output).resolve() != base.resolve() and (not Path(args.output).exists() or Path(args.output).read_bytes() != raw):
                atomic_bytes(args.output, raw)
            if pages is not None and pages != original_pages:
                write_provenance(getattr(args, 'state_file', None), raw, data['generatedAt'], pages)
        return True
    for tier in ('neptune', 'mullion', 'venus'):
        data[tier] = sorted(appid for appid, value in new_tiers.items() if value == tier)
    data['generatedAt'] = server_time
    encoded = encode_json(data)
    if len(encoded) >= 20_000_000:
        raise ValueError('Index exceeds 20 MB')
    if not args.dry_run:
        atomic_bytes(args.output, encoded)
        if pages is not None:
            write_provenance(getattr(args, 'state_file', None), encoded, server_time, pages)
    print(f'Incremental: {len(ids)} changed pages; ' + ', '.join(f'{key}={len(data[key])}' for key in ('neptune', 'mullion', 'venus')), flush=True)
    return True


def run(args):
    client = Client(args.proxy)
    if not args.full and incremental(args, client):
        return
    checkpoint = Path(args.checkpoint)
    state = None
    if checkpoint.exists():
        with checkpoint.open(encoding='utf-8') as stream:
            saved = json.load(stream)
        if saved.get('max_pages') != args.max_pages:
            raise ValueError('Checkpoint --max-pages differs; choose a different checkpoint')
        try:
            retention = probe_retention(client)
            started = parse_timestamp(saved['scanStartedAt'])
            if not retention:
                raise ValueError('recentchanges retention is unverifiable')
            if 'pages' not in saved:
                raise ValueError('missing page provenance')
            if started > retention[1]:
                raise ValueError('scan watermark is in the future')
            if started - dt.timedelta(seconds=60) < retention[2]:
                raise ValueError('scan watermark overlap is older than recentchanges retention')
            state = saved
            print('Resuming checkpoint', flush=True)
        except (KeyError, ValueError, TypeError, AttributeError) as error:
            print(f'Checkpoint cannot safely resume ({error}); restarting full scan', flush=True)
    if state is None:
        result = client.query({'curtimestamp': 1})
        watermark = result.get('curtimestamp')
        try:
            parse_timestamp(watermark)
        except (ValueError, TypeError, AttributeError) as error:
            raise ValueError(f'Invalid full scan server watermark: {error}') from error
        state = {'max_pages': args.max_pages, 'page_ids': [], 'ei_continue': None, 'enumerated': False,
                 'batch': 0, 'pages': {}, 'scanned': 0, 'scanStartedAt': watermark}
    while not state['enumerated']:
        params = {'list': 'embeddedin', 'eititle': 'Template:API', 'einamespace': 0, 'eilimit': 500}
        if state['ei_continue']:
            params.update(state['ei_continue'])
        result = client.query(params)
        state['page_ids'].extend(page['pageid'] for page in result['query']['embeddedin'])
        if args.max_pages is not None and len(state['page_ids']) >= args.max_pages:
            state['page_ids'] = state['page_ids'][:args.max_pages]
            state['enumerated'] = True
        else:
            state['ei_continue'] = result.get('continue')
            state['enumerated'] = not bool(state['ei_continue'])
        if not args.dry_run:
            atomic_json(checkpoint, state)
        print(f"Enumerated {len(state['page_ids'])} pages", flush=True)
    ids = state['page_ids']
    while state['batch'] * 50 < len(ids):
        batch_ids = ids[state['batch'] * 50:state['batch'] * 50 + 50]
        state['pages'].update(fetch_pages(client, batch_ids, False))
        state['scanned'] += len(batch_ids)
        state['batch'] += 1
        if not args.dry_run and state['batch'] % 5 == 0:
            atomic_json(checkpoint, state)
        print(f"Scanned {state['scanned']}/{len(ids)} pages", flush=True)
    if not args.dry_run:
        atomic_json(checkpoint, state)
    result = make_output(rank_pages(state['pages']))
    result['generatedAt'] = state['scanStartedAt']
    encoded = encode_json(result)
    if len(encoded) >= 20_000_000:
        raise ValueError('Index exceeds 20 MB')
    if not args.dry_run:
        atomic_bytes(args.output, encoded)
        write_provenance(getattr(args, 'state_file', None), encoded, result['generatedAt'], state['pages'])
    print(f"Finished: {state['scanned']} pages, " + ', '.join(f"{key}={len(result[key])}" for key in ('neptune', 'mullion', 'venus')) + f', {len(encoded)} bytes', flush=True)
    if not args.dry_run:
        checkpoint.unlink()


def _paths_alias(a: Path, b: Path) -> bool:
    return a.resolve() == b.resolve() or (a.exists() and b.exists() and a.samefile(b))


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument('--output', default=str(Path(__file__).resolve().parents[2] / 'Resources/steam-graphics-index.json'))
    parser.add_argument('--base-index', help='Existing index to update incrementally (default: output)')
    parser.add_argument('--full', action='store_true', help='Force a full scan')
    parser.add_argument('--checkpoint', default='/tmp/pcgw-index-checkpoint.json')
    parser.add_argument('--state-file', help='Optional compressed provenance cache')
    parser.add_argument('--proxy')
    parser.add_argument('--max-pages', type=int)
    parser.add_argument('--dry-run', action='store_true', help='Do not write the output or delete the checkpoint')
    args = parser.parse_args()
    if args.max_pages is not None and args.max_pages <= 0:
        parser.error('--max-pages must be positive')
    if args.max_pages is not None and not args.dry_run:
        parser.error('--max-pages requires --dry-run')
    output = Path(args.output).resolve()
    base = Path(args.base_index).resolve() if args.base_index else output
    checkpoint = Path(args.checkpoint).resolve()
    state = Path(args.state_file).resolve() if args.state_file else None
    if state is not None and any(_paths_alias(state, path) for path in (output, base, checkpoint)):
        parser.error('--state-file must not alias output, base index, or checkpoint')
    if any(_paths_alias(checkpoint, path) for path in (output, base)):
        parser.error('--checkpoint must not alias output or base index')
    run(args)


if __name__ == '__main__':
    main()
