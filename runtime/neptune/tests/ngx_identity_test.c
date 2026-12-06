/* Host-buildable test for the opt-in adapter identity overrides in
 * npt_overrides_dxgi_adapter.c and the minimal nvapi64 surface.  The
 * production .c files are compiled into this test executable together
 * with npt_ngx_visibility.c under NPT_NGX_TEST_HOOKS; this file
 * supplies the host-call boundary (default GetDesc* thunks), a fake
 * bridge tear-off with controllable Caps, a fake System32 payload
 * fixture, and stubs for the COM runtime externs.  Covers the
 * candidate/hash/module gating, identity field preservation across all
 * four desc tiers, the nvapi id table, and consumer call-order
 * independence. */

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "ngx/npt_ngx_visibility.h"
#include "ngx/npt_sha256.h"

#include "npt_com.h"
#include "npt_display.h"
#include "npt_env.h"
#include "npt_ngx_bridge_v1.h"
#include "npt_overrides.h"

#include "neptune-protocol/npt_protocol_client_idxgiadapter.h"

#define CHECK(x) do { if (!(x)) { \
   fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); \
   exit(1); } } while (0)

/* ---------- stubs for the production TU's externals ---------- */

struct npt_env npt_env;
struct npt_idxgiadapter4_client_vtbl npt_idxgiadapter4_default_vtbl_storage;

void
npt_com_register_family(const GUID *const *tier_iids, size_t aux_size,
                        npt_com_aux_init_fn aux_init)
{
   (void)tier_iids; (void)aux_size; (void)aux_init;
}

void *
npt_com_get_or_wrap(struct npt_device *dev, const GUID *iid,
                    uint64_t host_id,
                    struct npt_com_base *parent_wrapper)
{
   (void)dev; (void)iid; (void)host_id; (void)parent_wrapper;
   return NULL;
}

void
npt_output_aux_populate(struct npt_com_base *out_com,
                        uint32_t connector_index,
                        const struct npt_output_info *info)
{
   (void)out_com; (void)connector_index; (void)info;
}

/* Default GetDesc* thunks: fill host-side sentinel values. */

static void
fill_desc_sentinel(WCHAR description[128], UINT *vendor, UINT *device,
                   UINT *subsys, UINT *rev, LUID *luid)
{
   static const char name[] = "Brinewell Virtual Adapter";
   size_t i;
   for (i = 0; i < sizeof(name) - 1; i++)
      description[i] = (WCHAR)(uint8_t)name[i];
   description[i] = 0;
   *vendor = 0x1234;
   *device = 0x5678;
   *subsys = 0xaaaa;
   *rev = 0xbb;
   luid->LowPart = 0x0badc0de;
   luid->HighPart = 0x12345678;
}

HRESULT NPT_STDMETHODCALLTYPE
npt_idxgiadapter_default_GetDesc(void *self, DXGI_ADAPTER_DESC *pDesc)
{
   (void)self;
   if (!pDesc)
      return NPT_E_POINTER;
   memset(pDesc, 0, sizeof(*pDesc));
   fill_desc_sentinel(pDesc->Description, &pDesc->VendorId,
                      &pDesc->DeviceId, &pDesc->SubSysId,
                      &pDesc->Revision, &pDesc->AdapterLuid);
   pDesc->DedicatedVideoMemory = 0x1000;
   return NPT_S_OK;
}

HRESULT NPT_STDMETHODCALLTYPE
npt_idxgiadapter1_default_GetDesc1(void *self, DXGI_ADAPTER_DESC1 *pDesc)
{
   (void)self;
   if (!pDesc)
      return NPT_E_POINTER;
   memset(pDesc, 0, sizeof(*pDesc));
   fill_desc_sentinel(pDesc->Description, &pDesc->VendorId,
                      &pDesc->DeviceId, &pDesc->SubSysId,
                      &pDesc->Revision, &pDesc->AdapterLuid);
   pDesc->Flags = 7;
   return NPT_S_OK;
}

HRESULT NPT_STDMETHODCALLTYPE
npt_idxgiadapter2_default_GetDesc2(void *self, DXGI_ADAPTER_DESC2 *pDesc)
{
   (void)self;
   if (!pDesc)
      return NPT_E_POINTER;
   memset(pDesc, 0, sizeof(*pDesc));
   fill_desc_sentinel(pDesc->Description, &pDesc->VendorId,
                      &pDesc->DeviceId, &pDesc->SubSysId,
                      &pDesc->Revision, &pDesc->AdapterLuid);
   pDesc->Flags = 9;
   return NPT_S_OK;
}

HRESULT NPT_STDMETHODCALLTYPE
npt_idxgiadapter4_default_GetDesc3(void *self, DXGI_ADAPTER_DESC3 *pDesc)
{
   (void)self;
   if (!pDesc)
      return NPT_E_POINTER;
   memset(pDesc, 0, sizeof(*pDesc));
   fill_desc_sentinel(pDesc->Description, &pDesc->VendorId,
                      &pDesc->DeviceId, &pDesc->SubSysId,
                      &pDesc->Revision, &pDesc->AdapterLuid);
   return NPT_S_OK;
}

/* Fake bridge tear-off with a controllable Caps answer. */

static uint32_t g_caps_sr = 1;
static uint32_t g_caps_result = NPT_SR_RESULT_SUCCESS;
static unsigned g_caps_calls;

static NPT_SR_HRESULT NPT_SR_METHODCALLTYPE
tb_qi(NptNgxBridgeV1 *self, const NptSrGuid *riid, void **out)
{
   (void)self; (void)riid;
   if (out) *out = NULL;
   return NPT_SR_E_NOINTERFACE;
}
static uint32_t NPT_SR_METHODCALLTYPE
tb_addref(NptNgxBridgeV1 *self) { (void)self; return 2; }
static uint32_t NPT_SR_METHODCALLTYPE
tb_release(NptNgxBridgeV1 *self) { (void)self; return 1; }
static NPT_SR_HRESULT NPT_SR_METHODCALLTYPE
tb_get_ref(NptNgxBridgeV1 *self, uint32_t *kind,
           uintptr_t *cookie, uint64_t *object_id)
{
   (void)self;
   *kind = NPT_SR_KIND_ADAPTER;
   *cookie = 0;
   *object_id = 0xad;
   return NPT_SR_S_OK;
}
static uint32_t NPT_SR_METHODCALLTYPE
tb_caps(NptNgxBridgeV1 *self, uint32_t *sr)
{
   (void)self;
   ++g_caps_calls;
   *sr = g_caps_sr;
   return g_caps_result;
}
static uint32_t NPT_SR_METHODCALLTYPE
tb_nop(NptNgxBridgeV1 *self)
{
   (void)self;
   return NPT_SR_RESULT_NOT_SUPPORTED;
}

static const NptNgxBridgeV1Vtbl tb_vtbl = {
   tb_qi, tb_addref, tb_release, tb_get_ref, tb_caps,
   (uint32_t (NPT_SR_METHODCALLTYPE *)(NptNgxBridgeV1 *, uint64_t,
                                       uint32_t))tb_nop,
   (uint32_t (NPT_SR_METHODCALLTYPE *)(NptNgxBridgeV1 *, uint64_t,
                                       const NptSrCreateV1 *,
                                       uint64_t *))tb_nop,
   (uint32_t (NPT_SR_METHODCALLTYPE *)(NptNgxBridgeV1 *, uint64_t,
                                       const NptSrEvalIdsV1 *))tb_nop,
   (uint32_t (NPT_SR_METHODCALLTYPE *)(NptNgxBridgeV1 *, uint64_t))tb_nop,
   tb_nop,
};

static NptNgxBridgeV1 tb_bridge = {&tb_vtbl};

HRESULT
npt_ngx_bridge_query_interface(void *self, const GUID *riid, void **out)
{
   (void)self; (void)riid;
   if (!out)
      return NPT_E_POINTER;
   *out = &tb_bridge;
   return NPT_S_OK;
}

/* nvapi64.c symbols */
void *nvapi_QueryInterface(uint32_t id);

static unsigned luid_attempts;

int
npt_nvapi_test_get_luid(uint32_t out[2])
{
   if (++luid_attempts == 1)
      return 0;
   out[0] = 0x0badc0de;
   out[1] = 0x12345678;
   return 1;
}

static int test_vidmem_ok;
static uint64_t test_vidmem_budget;
static uint64_t test_vidmem_usage;

int
npt_nvapi_test_query_vidmem(uint64_t *budget, uint64_t *usage)
{
   if (!test_vidmem_ok)
      return 0;
   *budget = test_vidmem_budget;
   *usage = test_vidmem_usage;
   return 1;
}

struct vis_registry_ops {
   int (*read)(void *, unsigned, const char *, uint32_t *, uint8_t **, uint32_t *);
   int (*write)(void *, unsigned, const char *, uint32_t, const void *, uint32_t);
   int (*remove)(void *, unsigned, const char *);
};

void npt_ngx_vis_test_registry(const struct vis_registry_ops *, void *, unsigned,
                               bool, uint32_t, const void *, uint32_t);

struct mock_value {
   bool present;
   uint32_t type, size;
   uint8_t data[128];
};

struct mock_registry {
   struct mock_value values[9][5];
};

static struct mock_value *
mock_slot(void *ctx, unsigned i, const char *name)
{
   struct mock_registry *r = ctx;
   unsigned slot = !name ? 0 : !strcmp(name, "Managed") ? 1 :
                   !strcmp(name, "HadOrig") ? 2 : !strcmp(name, "OrigType") ? 3 : 4;
   CHECK(i < 9 && (!name || slot != 4 || !strcmp(name, "OrigData")));
   return &r->values[i][slot];
}

static int
mock_read(void *ctx, unsigned i, const char *name, uint32_t *type,
          uint8_t **data, uint32_t *size)
{
   struct mock_value *v = mock_slot(ctx, i, name);
   if (!v->present)
      return 0;
   *data = malloc(v->size ? v->size : 1);
   CHECK(*data);
   memcpy(*data, v->data, v->size);
   *type = v->type;
   *size = v->size;
   return 1;
}

static int
mock_write(void *ctx, unsigned i, const char *name, uint32_t type,
           const void *data, uint32_t size)
{
   struct mock_value *v = mock_slot(ctx, i, name);
   CHECK(size <= sizeof(v->data));
   v->present = true;
   v->type = type;
   v->size = size;
   memcpy(v->data, data, size);
   return 1;
}

static int
mock_remove(void *ctx, unsigned i, const char *name)
{
   struct mock_value *v = mock_slot(ctx, i, name);
   int present = v->present;
   v->present = false;
   return present;
}

const wchar_t *npt_ngx_vis_test_registry_path(unsigned);

static void
test_registry_lifecycle(void)
{
   CHECK(!wcscmp(npt_ngx_vis_test_registry_path(5), L"SYSTEM\\CurrentControlSet\\Services\\nvlddmkm"));
   CHECK(!wcscmp(npt_ngx_vis_test_registry_path(6), L"SYSTEM\\CurrentControlSet\\Services\\nvlddmkm\\Parameters"));
   static const struct vis_registry_ops ops = {mock_read, mock_write, mock_remove};
   struct mock_registry r = {0};
   const uint32_t one = 1, two = 2, original = 27, third_party = 43;
   CHECK(!wcscmp(npt_ngx_vis_test_registry_path(7), L"SYSTEM\\CurrentControlSet\\Control\\GraphicsDrivers"));
   CHECK(!wcscmp(npt_ngx_vis_test_registry_path(8), L"SYSTEM\\ControlSet001\\Control\\GraphicsDrivers"));
   CHECK(mock_write(&r, 7, NULL, 4, &original, sizeof(original)) == 1);
   const uint8_t path[] = { 'C', 0, ':', 0, 0, 0 };
   const uint8_t old_path[] = { 'D', 0, ':', 0, 0, 0 };
   CHECK(mock_write(&r, 1, NULL, 4, &original, sizeof(original)) == 1);
   CHECK(mock_write(&r, 2, NULL, 2, old_path, sizeof(old_path)) == 1);
   CHECK(mock_write(&r, 3, NULL, 4, &original, sizeof(original)) == 1);
   for (unsigned i = 0; i < 9; i++)
      npt_ngx_vis_test_registry(&ops, &r, i, true, i == 2 ? 1 : 4,
                                i == 2 ? (const void *)path : i >= 7 ? (const void *)&two : (const void *)&one,
                                i == 2 ? sizeof(path) : sizeof(one));
   CHECK(r.values[0][0].present && r.values[0][1].present);
   CHECK(r.values[1][4].present && r.values[2][4].present);
   for (unsigned i = 3; i < 7; i++)
      CHECK(r.values[i][0].present && r.values[i][0].type == 4 &&
            r.values[i][0].size == sizeof(one) &&
            !memcmp(r.values[i][0].data, &one, sizeof(one)));
   CHECK(mock_write(&r, 1, NULL, 4, &third_party, sizeof(third_party)) == 1);
   for (unsigned i = 0; i < 9; i++)
      npt_ngx_vis_test_registry(&ops, &r, i, true, i == 2 ? 1 : 4,
                                i == 2 ? (const void *)path : i >= 7 ? (const void *)&two : (const void *)&one,
                                i == 2 ? sizeof(path) : sizeof(one));
   CHECK(!memcmp(r.values[1][4].data, &original, sizeof(original)));
   for (unsigned i = 0; i < 9; i++)
      npt_ngx_vis_test_registry(&ops, &r, i, false, i == 2 ? 1 : 4,
                                i == 2 ? (const void *)path : i >= 7 ? (const void *)&two : (const void *)&one,
                                i == 2 ? sizeof(path) : sizeof(one));
   CHECK(!r.values[0][0].present);
   CHECK(r.values[7][0].present && !memcmp(r.values[7][0].data, &original, sizeof(original)));
   CHECK(!r.values[8][0].present);
   CHECK(r.values[1][0].type == 4 && r.values[1][0].size == sizeof(original) &&
         !memcmp(r.values[1][0].data, &original, sizeof(original)));
   CHECK(r.values[2][0].type == 2 && r.values[2][0].size == sizeof(old_path) &&
         !memcmp(r.values[2][0].data, old_path, sizeof(old_path)));
   CHECK(r.values[3][0].present && r.values[3][0].type == 4 &&
         r.values[3][0].size == sizeof(original) &&
         !memcmp(r.values[3][0].data, &original, sizeof(original)));
   CHECK(!r.values[4][0].present && !r.values[5][0].present && !r.values[6][0].present);
   for (unsigned i = 0; i < 9; i++)
      for (unsigned j = 1; j < 5; j++)
         CHECK(!r.values[i][j].present);
   npt_ngx_vis_test_registry(&ops, &r, 0, true, 4, &one, sizeof(one));
   CHECK(mock_write(&r, 0, NULL, 4, &third_party, sizeof(third_party)) == 1);
   npt_ngx_vis_test_registry(&ops, &r, 0, false, 4, &one, sizeof(one));
   CHECK(r.values[0][0].present &&
         !memcmp(r.values[0][0].data, &third_party, sizeof(third_party)));
   CHECK(!r.values[0][1].present);
}

/* ---------- helpers ---------- */

/* Fake System32 directory holding the two payload files; the matching
 * env hashes are computed from the real bytes. */
static char g_sysdir[512];
static char g_core_hex[65];
static char g_nvapi_hex[65];
static char g_mod_core[600];
static char g_mod_nvapi[600];

static void
write_fixture(const char *name, const char *content)
{
   char path[600];
   snprintf(path, sizeof(path), "%s/%s", g_sysdir, name);
   FILE *f = fopen(path, "wb");
   CHECK(f);
   CHECK(fwrite(content, 1, strlen(content), f) == strlen(content));
   fclose(f);
}

static void
hex_of_file(const char *name, char out[65])
{
   char path[600];
   snprintf(path, sizeof(path), "%s/%s", g_sysdir, name);
   FILE *f = fopen(path, "rb");
   CHECK(f);
   npt_sha256_ctx c;
   npt_sha256_init(&c);
   uint8_t buf[8192];
   size_t n;
   while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
      npt_sha256_update(&c, buf, n);
   fclose(f);
   uint8_t dig[32];
   npt_sha256_final(&c, dig);
   for (unsigned i = 0; i < 32; i++)
      snprintf(out + i * 2, 3, "%02x", dig[i]);
}

static void
make_sysdir(void)
{
   strcpy(g_sysdir, "/tmp/nptngxvis-idXXXXXX");
   CHECK(mkdtemp(g_sysdir) != NULL);
   write_fixture("nvngx.dll", "npt-core-payload-v2");
   write_fixture("nvapi64.dll", "npt-nvapi-payload-v2");
   hex_of_file("nvngx.dll", g_core_hex);
   hex_of_file("nvapi64.dll", g_nvapi_hex);
   snprintf(g_mod_core, sizeof(g_mod_core), "%s/nvngx.dll", g_sysdir);
   snprintf(g_mod_nvapi, sizeof(g_mod_nvapi), "%s/nvapi64.dll", g_sysdir);
   npt_ngx_vis_test_setup(g_sysdir, NULL, NULL, NULL);
}

static void
set_active()
{
   setenv("BRINEWELL_NGX_SR_CANDIDATE", "1", 1);
   setenv("BRINEWELL_NEPTUNE_BACKEND", "d3dmetal", 1);
   setenv("BRINEWELL_NGX_CORE_SHA256", g_core_hex, 1);
   setenv("BRINEWELL_NGX_NVAPI_SHA256", g_nvapi_hex, 1);
   npt_ngx_vis_test_reset();
}

static void
clear_env()
{
   unsetenv("BRINEWELL_NGX_SR_ACTIVE");
   unsetenv("BRINEWELL_NGX_SR_CANDIDATE");
   unsetenv("BRINEWELL_NEPTUNE_BACKEND");
   unsetenv("BRINEWELL_NGX_CORE_SHA256");
   unsetenv("BRINEWELL_NGX_NVAPI_SHA256");
   npt_ngx_vis_test_reset();
}

/* struct npt_adapter_aux layout is private to the production TU; its
 * first member is the mutex and the caps cache starts zeroed, so a
 * zeroed buffer plus an inited first-member lock is a valid aux. */
static struct npt_com_base *
make_adapter()
{
   struct npt_com_base *com = (struct npt_com_base *)calloc(1, 512);
   com->aux = calloc(1, 4096);
   mtx_init((mtx_t *)com->aux, mtx_plain);
   return com;
}

static bool
desc_has_spoofed(const WCHAR description[128], UINT vendor, UINT device)
{
   static const char want[] = "NVIDIA GeForce RTX 4060";
   for (size_t i = 0; i < sizeof(want) - 1; i++) {
      if (description[i] != (WCHAR)(uint8_t)want[i])
         return false;
   }
   return description[sizeof(want) - 1] == 0 && vendor == 0x10de &&
          device == 0x2882;
}

/* ---------- tests ---------- */

static void
test_desc_spoof()
{
   npt_overrides_dxgi_adapter_init();
   struct npt_idxgiadapter4_client_vtbl *vt =
      &npt_idxgiadapter4_default_vtbl_storage;
   CHECK(vt->GetDesc != NULL && vt->GetDesc1 != NULL &&
         vt->GetDesc2 != NULL && vt->GetDesc3 != NULL);

   /* Inactive: original identity, env gate before any wire call. */
   clear_env();
   struct npt_com_base *com = make_adapter();
   DXGI_ADAPTER_DESC d;
   CHECK(vt->GetDesc(com, &d) == NPT_S_OK);
   CHECK(d.VendorId == 0x1234 && d.DeviceId == 0x5678);
   CHECK(d.Description[0] == 'B');
   CHECK(g_caps_calls == 0);

   /* Candidate set but backend not d3dmetal: unchanged, still no wire
    * call. */
   setenv("BRINEWELL_NGX_SR_CANDIDATE", "1", 1);
   setenv("BRINEWELL_NGX_CORE_SHA256", g_core_hex, 1);
   setenv("BRINEWELL_NGX_NVAPI_SHA256", g_nvapi_hex, 1);
   setenv("BRINEWELL_NEPTUNE_BACKEND", "virgl", 1);
   npt_ngx_vis_test_reset();
   memset(&d, 0, sizeof(d));
   CHECK(vt->GetDesc(com, &d) == NPT_S_OK);
   CHECK(d.VendorId == 0x1234);
   CHECK(g_caps_calls == 0);

   /* Fully active: spoofed identity, everything else preserved. */
   set_active();
   memset(&d, 0, sizeof(d));
   CHECK(vt->GetDesc(com, &d) == NPT_S_OK);
   CHECK(desc_has_spoofed(d.Description, d.VendorId, d.DeviceId));
   CHECK(d.AdapterLuid.LowPart == 0x0badc0de &&
         d.AdapterLuid.HighPart == 0x12345678);
   CHECK(d.DedicatedVideoMemory == 0x1000);
   CHECK(d.SubSysId == 0xaaaa && d.Revision == 0xa1);
   CHECK(g_caps_calls == 1);

   /* Caps cached per adapter: second call does not re-query. */
   memset(&d, 0, sizeof(d));
   CHECK(vt->GetDesc(com, &d) == NPT_S_OK);
   CHECK(g_caps_calls == 1);

   /* All four desc tiers: same spoof, LUID byte-identical, other
    * fields untouched. */
   DXGI_ADAPTER_DESC1 d1;
   DXGI_ADAPTER_DESC2 d2;
   DXGI_ADAPTER_DESC3 d3;
   memset(&d1, 0, sizeof(d1));
   memset(&d2, 0, sizeof(d2));
   memset(&d3, 0, sizeof(d3));
   CHECK(vt->GetDesc1(com, &d1) == NPT_S_OK);
   CHECK(vt->GetDesc2(com, &d2) == NPT_S_OK);
   CHECK(vt->GetDesc3(com, &d3) == NPT_S_OK);
   CHECK(desc_has_spoofed(d1.Description, d1.VendorId, d1.DeviceId));
   CHECK(desc_has_spoofed(d2.Description, d2.VendorId, d2.DeviceId));
   CHECK(desc_has_spoofed(d3.Description, d3.VendorId, d3.DeviceId));
   CHECK(d1.Flags == 7 && d2.Flags == 9);
   CHECK(!memcmp(&d.AdapterLuid, &d1.AdapterLuid, sizeof(LUID)));
   CHECK(!memcmp(&d.AdapterLuid, &d2.AdapterLuid, sizeof(LUID)));
   CHECK(!memcmp(&d.AdapterLuid, &d3.AdapterLuid, sizeof(LUID)));

   /* Negative caps on a fresh adapter: unchanged. */
   g_caps_sr = 0;
   struct npt_com_base *com2 = make_adapter();
   memset(&d, 0, sizeof(d));
   CHECK(vt->GetDesc(com2, &d) == NPT_S_OK);
   CHECK(d.VendorId == 0x1234);
   g_caps_sr = 2;
   struct npt_com_base *com_d3d11 = make_adapter();
   memset(&d, 0, sizeof(d));
   CHECK(vt->GetDesc(com_d3d11, &d) == NPT_S_OK);
   CHECK(desc_has_spoofed(d.Description, d.VendorId, d.DeviceId));
   g_caps_sr = 1;

   /* Caps transport failure: unchanged. */
   g_caps_result = NPT_SR_RESULT_FAIL;
   struct npt_com_base *com3 = make_adapter();
   memset(&d, 0, sizeof(d));
   CHECK(vt->GetDesc(com3, &d) == NPT_S_OK);
   CHECK(d.VendorId == 0x1234);
   g_caps_result = NPT_SR_RESULT_SUCCESS;
}

/* Process-side visibility gates seen through the two consumers in this
 * binary (adapter spoof + nvapi Initialize), in both call orders. */
static void
test_visibility_gates()
{
   typedef int32_t (*status_fn)(void);
   status_fn init = (status_fn)nvapi_QueryInterface(0x0150e828);
   struct npt_idxgiadapter4_client_vtbl *vt =
      &npt_idxgiadapter4_default_vtbl_storage;
   DXGI_ADAPTER_DESC d;

   /* Stale inherited ACTIVE=1 without a candidate: neither consumer
    * enables the NVIDIA-facing path. */
   clear_env();
   setenv("BRINEWELL_NGX_SR_ACTIVE", "1", 1);
   npt_ngx_vis_test_reset();
   struct npt_com_base *a = make_adapter();
   CHECK(vt->GetDesc(a, &d) == NPT_S_OK && d.VendorId == 0x1234);
   CHECK(init() != 0);
   free(a->aux);
   free(a);

   /* One payload DLL replaced (nvapi64.dll content no longer matches
    * the published hash): GetDesc first, then Initialize. */
   set_active();
   write_fixture("nvapi64.dll", "stock-nvapi");
   npt_ngx_vis_test_reset();
   a = make_adapter();
   CHECK(vt->GetDesc(a, &d) == NPT_S_OK && d.VendorId == 0x1234);
   CHECK(init() != 0);
   free(a->aux);
   free(a);

   /* Other file replaced, reversed order: Initialize first, then
    * GetDesc. */
   write_fixture("nvapi64.dll", "npt-nvapi-payload-v2");
   write_fixture("nvngx.dll", "foreign-core");
   npt_ngx_vis_test_reset();
   CHECK(init() != 0);
   a = make_adapter();
   CHECK(vt->GetDesc(a, &d) == NPT_S_OK && d.VendorId == 0x1234);
   free(a->aux);
   free(a);
   write_fixture("nvngx.dll", "npt-core-payload-v2");

   /* Missing payload file: the read fails outright. */
   set_active();
   {
      char missing[600];
      snprintf(missing, sizeof(missing), "%s/nvngx.dll", g_sysdir);
      CHECK(remove(missing) == 0);
   }
   npt_ngx_vis_test_reset();
   CHECK(init() != 0);
   write_fixture("nvngx.dll", "npt-core-payload-v2");

   /* Foreign same-name module outside System32. */
   npt_ngx_vis_test_setup(g_sysdir, "D:\\game\\nvngx.dll", NULL, NULL);
   npt_ngx_vis_test_reset();
   a = make_adapter();
   CHECK(vt->GetDesc(a, &d) == NPT_S_OK && d.VendorId == 0x1234);
   CHECK(init() != 0);
   free(a->aux);
   free(a);
   npt_ngx_vis_test_setup(g_sysdir, NULL, NULL, NULL);

   /* An underscore-only deployment is valid, but not from a subdirectory. */
   {
      char plain[600], subdir[600], underscore[600];
      snprintf(plain, sizeof(plain), "%s/nvngx.dll", g_sysdir);
      snprintf(underscore, sizeof(underscore), "%s/_nvngx.dll", g_sysdir);
      snprintf(subdir, sizeof(subdir), "%s/subdir/_nvngx.dll", g_sysdir);
      CHECK(remove(plain) == 0);
      write_fixture("_nvngx.dll", "npt-core-payload-v2");
      npt_ngx_vis_test_setup(g_sysdir, underscore, NULL, NULL);
      npt_ngx_vis_test_reset();
      CHECK(npt_ngx_visible_for_process());
      npt_ngx_vis_test_setup(g_sysdir, subdir, NULL, NULL);
      npt_ngx_vis_test_reset();
      CHECK(!npt_ngx_visible_for_process());
      CHECK(remove(underscore) == 0);
      write_fixture("nvngx.dll", "npt-core-payload-v2");
      npt_ngx_vis_test_setup(g_sysdir, NULL, NULL, NULL);
   }

   /* Positive: whichever consumer runs first publishes ACTIVE for the
    * process and both enable. */
   npt_ngx_vis_test_reset();
   CHECK(init() == 0);
   a = make_adapter();
   memset(&d, 0, sizeof(d));
   CHECK(vt->GetDesc(a, &d) == NPT_S_OK);
   CHECK(desc_has_spoofed(d.Description, d.VendorId, d.DeviceId));
   const char *act = getenv("BRINEWELL_NGX_SR_ACTIVE");
   CHECK(act && !strcmp(act, "1"));
   free(a->aux);
   free(a);
   {
      typedef int32_t (*status2_fn)(void);
      status2_fn unload = (status2_fn)nvapi_QueryInterface(0xd22bdd7e);
      CHECK(unload() == 0);
   }
}

typedef int32_t (*nvapi_status_fn)(void);

typedef struct {
   uint32_t version, architecture, implementation, revision;
} test_arch_info;

typedef struct {
   uint32_t version;
   uint8_t low_latency, fs_vrr, cpl_vsync;
   uint32_t interval;
   uint8_t game_sleep, reserved[121];
} test_sleep_status;

_Static_assert(sizeof(test_arch_info) == 16, "architecture info size");
_Static_assert(sizeof(test_sleep_status) == 136, "sleep status size");
_Static_assert(offsetof(test_sleep_status, version) == 0, "version offset");
_Static_assert(offsetof(test_sleep_status, low_latency) == 4, "low latency offset");
_Static_assert(offsetof(test_sleep_status, fs_vrr) == 5, "VRR offset");
_Static_assert(offsetof(test_sleep_status, cpl_vsync) == 6, "vsync offset");
_Static_assert(offsetof(test_sleep_status, interval) == 8, "interval offset");
_Static_assert(offsetof(test_sleep_status, game_sleep) == 12, "game sleep offset");
_Static_assert(offsetof(test_sleep_status, reserved) == 13, "reserved offset");

static void
test_nvapi_extra(void)
{
   typedef struct { uint32_t version; void *os_id; uint32_t count; void *handles[64]; uint32_t reserved[8]; } logical_data;
   typedef int32_t (*logical_info_fn)(void *, logical_data *);
   typedef int32_t (*arch_fn)(void *, test_arch_info *);
   typedef int32_t (*logical_fn)(void *, void **);
   typedef int32_t (*adapter_fn)(void *, void *);
   typedef int32_t (*name_fn)(void *, char *);
   typedef int32_t (*pci_fn)(void *, uint32_t *, uint32_t *, uint32_t *, uint32_t *);
   typedef int32_t (*sleep_fn)(void *, test_sleep_status *);
   typedef int32_t (*enum_fn)(void **, uint32_t *);
   arch_fn arch = (arch_fn)nvapi_QueryInterface(0xd8265d24);
   logical_fn logical = (logical_fn)nvapi_QueryInterface(0xadd604d1);
   adapter_fn adapter = (adapter_fn)nvapi_QueryInterface(0x0ff07fde);
   name_fn name = (name_fn)nvapi_QueryInterface(0xceee8e9f);
   pci_fn pci = (pci_fn)nvapi_QueryInterface(0x2ddfb66e);
   sleep_fn sleep_status = (sleep_fn)nvapi_QueryInterface(0xaef96ca1);
   nvapi_status_fn init = (nvapi_status_fn)nvapi_QueryInterface(0x0150e828);
   nvapi_status_fn unload = (nvapi_status_fn)nvapi_QueryInterface(0xd22bdd7e);
   enum_fn enumerate = (enum_fn)nvapi_QueryInterface(0xe5ac921f);
   CHECK(arch && logical && adapter && name && pci && sleep_status);
   void *gpu[64] = { NULL }, *lgpu = NULL, *lgpu2 = NULL;
   uint32_t count = 0, luid[2], luid2[2], device, subsystem, revision, ext;
   char full_name[64];
   test_arch_info info = { .version = 0x10010 };
   test_sleep_status sleep = { .version = 0x10088 };
   CHECK(arch(&count, &info) == -4);
   CHECK(logical(&count, &lgpu) == -4);
   CHECK(adapter(&count, luid) == -4);
   CHECK(name(&count, full_name) == -4);
   CHECK(pci(&count, &device, &subsystem, &revision, &ext) == -4);
   CHECK(sleep_status(&count, &sleep) == -4);
   set_active();
   CHECK(init() == 0 && enumerate(gpu, &count) == 0 && count == 1);
   CHECK(arch(NULL, &info) == -5 && arch(&count, &info) == -5);
   CHECK(arch(gpu[0], NULL) == -5);
   CHECK(arch(gpu[0], &info) == 0);
   CHECK(info.architecture == 0x190 && info.implementation == 0x7 && info.revision == 0x11);
   info.version = 0x20010;
   CHECK(arch(gpu[0], &info) == 0);
   CHECK(info.architecture == 0x190 && info.implementation == 0x7 && info.revision == 0x11);
   info.version = 0x20014;
   CHECK(arch(gpu[0], &info) == -9);
   CHECK(logical(NULL, &lgpu) == -5 && logical(&count, &lgpu) == -5);
   CHECK(logical(gpu[0], NULL) == -5 && logical(gpu[0], &lgpu) == 0);
   CHECK(logical(gpu[0], &lgpu2) == 0 && lgpu && lgpu == lgpu2);
   CHECK(adapter(NULL, luid) == -5 && adapter(&count, luid) == -5);
   CHECK(adapter(gpu[0], NULL) == -5);
   luid[0] = 0xaaaaaaaa;
   luid[1] = 0xbbbbbbbb;
   CHECK(adapter(gpu[0], luid) == -1);
   CHECK(luid[0] == 0xaaaaaaaa && luid[1] == 0xbbbbbbbb && luid_attempts == 1);
   CHECK(adapter(gpu[0], luid) == 0);
   CHECK(luid[0] == 0x0badc0de && luid[1] == 0x12345678 && luid_attempts == 2);
   CHECK(adapter(gpu[0], luid2) == 0 && !memcmp(luid, luid2, sizeof(luid)));
   CHECK(luid_attempts == 2);
   enum_fn enum_logical = (enum_fn)nvapi_QueryInterface(0x48b3ea59);
   logical_info_fn logical_info = (logical_info_fn)nvapi_QueryInterface(0x842b066e);
   void *logical_gpus[64] = {0};
   logical_data ld = { .version = 0x10000u | sizeof(ld), .os_id = luid2 };
   CHECK(enum_logical && logical_info && enum_logical(logical_gpus, &count) == 0);
   CHECK(count == 1 && logical_gpus[0] == lgpu);
   CHECK(logical_info(lgpu, &ld) == 0 && ld.count == 1 && ld.handles[0] == gpu[0]);
   CHECK(!memcmp(luid, luid2, sizeof(luid)));
   ld.version = 0; CHECK(logical_info(lgpu, &ld) == -9);
   CHECK(name(NULL, full_name) == -5 && name(&count, full_name) == -5);
   CHECK(name(gpu[0], NULL) == -5 && name(gpu[0], full_name) == 0);
   CHECK(!strcmp(full_name, "NVIDIA GeForce RTX 4060"));
   CHECK(pci(NULL, &device, &subsystem, &revision, &ext) == -5);
   CHECK(pci(&count, &device, &subsystem, &revision, &ext) == -5);
   CHECK(pci(gpu[0], NULL, &subsystem, &revision, &ext) == -5);
   CHECK(pci(gpu[0], &device, NULL, &revision, &ext) == -5);
   CHECK(pci(gpu[0], &device, &subsystem, NULL, &ext) == -5);
   CHECK(pci(gpu[0], &device, &subsystem, &revision, NULL) == -5);
   CHECK(pci(gpu[0], &device, &subsystem, &revision, &ext) == 0);
   CHECK(device == 0x288210de && subsystem == 0 && revision == 0xa1 && ext == 0x2882);
   CHECK(sleep_status(NULL, &sleep) == -5 && sleep_status(&count, NULL) == -5);
   sleep.version = 0x10010;
   CHECK(sleep_status(&count, &sleep) == -9);
   memset(&sleep, 0xff, sizeof(sleep));
   sleep.version = 0x10088;
   CHECK(sleep_status(&count, &sleep) == 0);
   CHECK(!sleep.low_latency && !sleep.fs_vrr && !sleep.cpl_vsync &&
         !sleep.interval && !sleep.game_sleep && sleep.reserved[0] == 0);
   CHECK(unload() == 0);
}

int32_t npt_ngx_test_kmt_enum2(void *);
int32_t npt_ngx_test_kmt_open(void *);
int32_t npt_ngx_test_kmt_close(void *);
int32_t npt_ngx_test_kmt_query(void *);

struct test_kmt_query { uint32_t adapter, type; void *data; uint32_t size; };
void npt_ngx_test_kmt_set_query(int32_t (*fn)(struct test_kmt_query *));
static int32_t test_failed_query(struct test_kmt_query *p)
{
   (void)p;
   return (int32_t)0xc00000bbu;
}

static void
test_kmt(void)
{
   struct { uint32_t low; int32_t high; uint32_t adapter; } open = { 0x0badc0de, 0x12345678, 0 };
   struct { uint32_t adapter; } close;
   struct { uint32_t adapter, type; void *data; uint32_t size; } query;
   uint32_t data = 0xffffffffu;
   npt_ngx_test_kmt_set_query(test_failed_query);
   query.adapter = 42; query.type = 70; query.data = &data; query.size = 4;
   CHECK(npt_ngx_test_kmt_query(&query) == (int32_t)0xc00000bbu && data == 0xffffffffu);
   CHECK(npt_ngx_test_kmt_query(NULL) == (int32_t)0xc00000bbu);
   query.adapter = 0; CHECK(npt_ngx_test_kmt_query(&query) == (int32_t)0xc00000bbu);
   struct { uint32_t low; int32_t high; uint32_t adapter; } other = {1, 0, 0};
   CHECK(npt_ngx_test_kmt_open(&other) != 0 && other.adapter == 0);
   CHECK(npt_ngx_test_kmt_open(&open) == 0 && open.adapter != 0);
   query.adapter = open.adapter; query.size = 3; CHECK(npt_ngx_test_kmt_query(&query) == (int32_t)0xc000000du);
   query.size = 4; query.data = NULL; CHECK(npt_ngx_test_kmt_query(&query) == (int32_t)0xc000000du);
   uint32_t ids[8] = {0};
   query.type = 31; query.data = ids; query.size = 27; CHECK(npt_ngx_test_kmt_query(&query) == (int32_t)0xc000000du);
   query.size = sizeof(ids); ids[0] = 1; CHECK(npt_ngx_test_kmt_query(&query) == (int32_t)0xc00000bbu);
   ids[0] = 0; ids[7] = 42; CHECK(npt_ngx_test_kmt_query(&query) == 0);
   CHECK(ids[0] == 0 && ids[1] == 0x10de && ids[2] == 0x2882 && ids[3] == 0x10de && ids[4] == 0x2882 && ids[5] == 0xa1 && ids[6] == 0 && ids[7] == 0);
   npt_ngx_test_kmt_set_query(NULL);
   query.adapter = open.adapter; query.type = 70; query.data = &data; query.size = 4;
   CHECK(npt_ngx_test_kmt_query(&query) == 0 && data == 7);
   query.type = 13;
   CHECK(npt_ngx_test_kmt_query(&query) == 0 && data == 3000);
   query.type = 99;
   CHECK((uint32_t)npt_ngx_test_kmt_query(&query) == 0xc00000bbu);
   close.adapter = open.adapter;
   CHECK(npt_ngx_test_kmt_close(&close) == 0);
   query.type = 70; data = 123;
   CHECK(npt_ngx_test_kmt_query(&query) == (int32_t)0xc00000bbu && data == 123);
   struct { uint32_t adapter, low; int32_t high; uint32_t sources; int32_t precise; } adapters[2] = {{0}};
   struct { uint32_t count, pad; void *adapters; } enumeration = {0, 0, NULL};
   CHECK(npt_ngx_test_kmt_enum2(NULL) == (int32_t)0xc000000du);
   CHECK(npt_ngx_test_kmt_enum2(&enumeration) == 0 && enumeration.count == 1);
   enumeration.adapters = adapters; enumeration.count = 2;
   CHECK(npt_ngx_test_kmt_enum2(&enumeration) == 0 && enumeration.count == 1);
   CHECK(adapters[0].adapter != 0 && adapters[0].low == 0x0badc0de && adapters[0].high == 0x12345678);
   query.adapter = adapters[0].adapter; query.type = 70; data = 0;
   CHECK(npt_ngx_test_kmt_query(&query) == 0 && data == 7);
   open.low = 0;
   CHECK(npt_ngx_test_kmt_open(&open) != 0);
}

static void
test_reflex(void)
{
   typedef int32_t (*params_fn)(void *, void *);
   typedef int32_t (*device_fn)(void *);
   typedef int32_t (*type_fn)(void *, uint32_t);
   typedef int32_t (*mem_fn)(void *, uint64_t *, uint64_t *);
   params_fn set = (params_fn)nvapi_QueryInterface(0xac1ca9e0);
   params_fn get = (params_fn)nvapi_QueryInterface(0xaef96ca1);
   params_fn marker = (params_fn)nvapi_QueryInterface(0xd9984c05);
   params_fn latency = (params_fn)nvapi_QueryInterface(0x1a587f9c);
   params_fn async = (params_fn)nvapi_QueryInterface(0x13c98f73);
   device_fn sleep = (device_fn)nvapi_QueryInterface(0x852cd1d2);
   device_fn hint = (device_fn)nvapi_QueryInterface(0x548c224f);
   type_fn notify = (type_fn)nvapi_QueryInterface(0x03d6e8cb);
   mem_fn memory = (mem_fn)nvapi_QueryInterface(0x26322bc3);
   nvapi_status_fn init = (nvapi_status_fn)nvapi_QueryInterface(0x0150e828);
   nvapi_status_fn unload = (nvapi_status_fn)nvapi_QueryInterface(0xd22bdd7e);
   CHECK(set && get && marker && latency && async && sleep && hint && notify && memory);
   uint8_t mode[48] = {0}, result[136], mark[96] = {0}, report[15400];
   uint32_t v, interval = 1234;
   int dev = 1;
   uint64_t total, free_bytes;
   CHECK(sleep(&dev) == -4);
   set_active();
   CHECK(init() == 0);
   for (unsigned i = 0; i < 2; i++) {
      v = i ? 0x10030 : 0x1002c;
      memcpy(mode, &v, 4); mode[4] = 1; mode[5] = 1;
      memcpy(mode + 8, &interval, 4);
      CHECK(set(&dev, mode) == 0);
      memset(result, 0xff, sizeof(result));
      v = i ? 0x10088 : 0x10084;
      memcpy(result, &v, 4);
      CHECK(get(&dev, result) == 0 && result[4] == 1);
      uint32_t actual; memcpy(&actual, result + 8, 4);
      CHECK(actual == interval);
      if (!i) CHECK(result[132] == 0xff);
   }
   CHECK(set(NULL, mode) == -5 && set(&dev, NULL) == -5);
   CHECK(sleep(&dev) == 0 && sleep(NULL) == -5);
   v = 0x10058; memcpy(mark, &v, 4);
   uint64_t frame = 42, observed;
   memcpy(mark + 8, &frame, 8);
   CHECK(marker(&dev, mark) == 0 && async(&dev, mark) == 0);
   for (uint32_t type = 1; type <= 6; ++type) {
      memcpy(mark + 16, &type, 4);
      CHECK(marker(&dev, mark) == 0);
   }
   v = 0x10060; memcpy(mark, &v, 4); CHECK(async(&dev, mark) == 0);
   v = 0x13c28; memset(report, 0xff, sizeof(report)); memcpy(report, &v, 4);
   CHECK(latency(&dev, report) == 0 && report[4] == 0 && report[15399] == 0);
   memcpy(&observed, report + 8 + 63 * 240, 8); CHECK(observed == 0);
   v = 0x10058; memcpy(mark, &v, 4);
   for (frame = 43; frame <= 105; ++frame) {
      memcpy(mark + 8, &frame, 8);
      uint32_t type = 5;
      memcpy(mark + 16, &type, 4);
      CHECK(marker(&dev, mark) == 0);
   }
   CHECK(latency(&dev, report) == 0);
   memcpy(&observed, report + 8 + 63 * 240, 8); CHECK(observed == 105);
   CHECK(hint(&dev) == 0 && hint(NULL) == -5);
   CHECK(notify(&dev, 4) == 0 && notify(&dev, 5) == -5);
   test_vidmem_ok = 0;
   CHECK(memory(&dev, &total, &free_bytes) == 0 && total == (8ull << 30) && free_bytes == (6ull << 30));
   test_vidmem_ok = 1;
   test_vidmem_budget = 4608ull << 20;
   test_vidmem_usage = 1500ull << 20;
   CHECK(memory(&dev, &total, &free_bytes) == 0 && total == (4608ull << 20) && free_bytes == (3108ull << 20));
   test_vidmem_usage = 5000ull << 20;
   CHECK(memory(&dev, &total, &free_bytes) == 0 && total == (4608ull << 20) && free_bytes == 0);
   CHECK(memory(&dev, &total, NULL) == 0 && memory(NULL, &total, NULL) == -5);
   CHECK(unload() == 0);
   CHECK(init() == 0);
   CHECK(latency(&dev, report) == 0);
   memcpy(&observed, report + 8 + 63 * 240, 8); CHECK(observed == 0);
   CHECK(unload() == 0);
}

static void
test_nvapi()
{
   typedef void *(*qi_fn)(uint32_t);
   qi_fn qi = nvapi_QueryInterface;

   CHECK(qi(0x0150e828) != NULL);
   CHECK(qi(0xd22bdd7e) != NULL);
   CHECK(qi(0x2926aaad) != NULL);
   CHECK(qi(0x01053fa5) != NULL);
   CHECK(qi(0x6c2d048c) != NULL);
   CHECK(qi(0xe5ac921f) != NULL);
   CHECK(qi(0x0) == NULL);
   CHECK(qi(0xffffffff) == NULL);
   CHECK(qi(0x33c7358c) == NULL);
   CHECK(qi(0xf3148c42) == NULL && qi(0x0694d52e) == NULL);
   typedef int32_t (*opcode_fn)(void *, uint32_t, bool *);
   opcode_fn opcode = (opcode_fn)qi(0x3dfacec8);
   bool supported = true;
   CHECK(opcode && opcode(NULL, 1, &supported) == -5);
   CHECK(opcode(&supported, 1, NULL) == -5);
   CHECK(opcode(&supported, 1, &supported) == 0 && !supported);

   /* Inactive: Initialize fails and EnumPhysicalGPUs refuses. */
   clear_env();
   nvapi_status_fn init = (nvapi_status_fn)qi(0x0150e828);
   nvapi_status_fn unload = (nvapi_status_fn)qi(0xd22bdd7e);
   CHECK(init() != 0);
   /* Unload before any successful Initialize is an error. */
   CHECK(unload() != 0);

   typedef int32_t (*enum_fn)(void **, uint32_t *);
   enum_fn enum_gpus = (enum_fn)qi(0xe5ac921f);
   void *gpus[64] = {NULL};
   uint32_t count = 0;
   CHECK(enum_gpus(gpus, &count) != 0);

   /* Active: one stable process-local handle. */
   set_active();
   CHECK(init() == 0);
   CHECK(enum_gpus(gpus, &count) == 0);
   CHECK(count == 1 && gpus[0] != NULL);
   void *gpus2[64] = {NULL};
   uint32_t count2 = 0;
   CHECK(enum_gpus(gpus2, &count2) == 0);
   CHECK(gpus2[0] == gpus[0]);

   typedef int32_t (*drv_fn)(uint32_t *, char *);
   drv_fn drv = (drv_fn)qi(0x2926aaad);
   uint32_t ver = 0;
   char branch[64];
   CHECK(drv(&ver, branch) == 0);
   CHECK(ver == 57000 && !strcmp(branch, "r570_00"));

   typedef int32_t (*str_fn)(char *);
   str_fn verstr = (str_fn)qi(0x01053fa5);
   char desc[64];
   CHECK(verstr(desc) == 0 && strlen(desc) > 0);

   typedef int32_t (*err_fn)(int32_t, char *);
   err_fn err = (err_fn)qi(0x6c2d048c);
   CHECK(err(0, desc) == 0 && !strcmp(desc, "NVAPI_OK"));

   /* Initialize/Unload are counted pairs: a second Initialize needs a
    * second Unload before the library deinitializes, and Unload past
    * zero is NVAPI_API_NOT_INITIALIZED. */
   nvapi_status_fn unload2 = unload;
   CHECK(init() == 0);
   CHECK(unload2() == 0);
   CHECK(enum_gpus(gpus, &count) == 0);
   CHECK(unload2() == 0);
   CHECK(unload2() == -4);
   CHECK(enum_gpus(gpus, &count) != 0);
   CHECK(init() == 0);
   memset(gpus, 0, sizeof(gpus));
   count = 0;
   CHECK(enum_gpus(gpus, &count) == 0);
   CHECK(count == 1 && gpus[1] == NULL);
   CHECK(unload2() == 0);
}


/* These local declarations intentionally model the public 64-bit wire ABI. */
typedef struct { uint32_t type, flags; uint8_t payload[48]; } rt_geom;
typedef struct { uint32_t type, flags, count, layout; union { uint64_t instances; const rt_geom *geoms; }; } rt_inputs;
typedef struct { uint32_t type, flags, count, layout, stride; union { uint64_t instances; const void *geoms; const void *const *ptrs; }; } rt_inputs_ex;
typedef struct { uint64_t dest; rt_inputs inputs; uint64_t source, scratch; } rt_desc;
typedef struct { uint64_t dest; rt_inputs_ex inputs; uint64_t source, scratch; } rt_desc_ex;
typedef struct { uint64_t result, scratch, update; } rt_info;
typedef struct { uint32_t version; const rt_inputs_ex *desc; rt_info *info; } rt_pre_params;
typedef struct { uint32_t version; const rt_desc_ex *desc; uint32_t count; const void *post; } rt_build_params;
typedef struct { void **vtable; int refs, calls, command, fail; } rt_mock;
static uint32_t rt_expected_count, rt_expected_type, rt_expected_layout;
static uint64_t rt_expected_instances;
static const void *rt_expected_post;
static const uint8_t *rt_expected_geoms[20];
static int32_t rt_qi(void *self, const void *iid, void **out)
{
   rt_mock *m = self;
   const uint8_t dev[16] = {0x3b,0x17,0x4f,0x8b,0xea,0x2f,0x80,0x4b,0x8f,0x58,0x43,0x07,0x19,0x1a,0xb9,0x5d};
   const uint8_t cmd[16] = {0x8e,0x31,0x54,0x87,0xa9,0xd3,0x41,0x45,0x98,0xcf,0x64,0x5b,0x50,0xdc,0x48,0x74};
   CHECK(!memcmp(iid, m->command ? cmd : dev, 16));
   if (m->fail) { *out = NULL; return -1; }
   ++m->refs; *out = self; return 0;
}
static uint32_t rt_release(void *self) { rt_mock *m = self; return --m->refs; }
static void rt_check_inputs(const rt_inputs *in)
{
   CHECK(in->type == rt_expected_type && in->flags == 4 && in->count == rt_expected_count);
   CHECK(in->layout == rt_expected_layout);
   if (!in->type) { CHECK(in->instances == rt_expected_instances); return; }
   if (!in->count) { CHECK(!in->geoms); return; }
   for (uint32_t i = 0; i < in->count; i++) {
      rt_geom expected;
      memcpy(&expected, rt_expected_geoms[i], sizeof(expected));
      expected.flags &= 3;
      if (expected.type == 1) memset(expected.payload + 24, 0, 24);
      CHECK(!memcmp(&in->geoms[i], &expected, sizeof(expected)));
   }
}
static void rt_prebuild(void *self, const rt_inputs *in, rt_info *info)
{
   rt_mock *m = self; ++m->calls;
   CHECK(!info->result && !info->scratch && !info->update);
   rt_check_inputs(in);
   info->result = 4096; info->scratch = 1024; info->update = 512;
}
static void rt_build(void *self, const rt_desc *desc, uint32_t count, const void *post)
{
   rt_mock *m = self; ++m->calls;
   CHECK(desc->dest == 11 && desc->source == 22 && desc->scratch == 33);
   CHECK(count == 1 && post == rt_expected_post);
   rt_check_inputs(&desc->inputs);
}
static void test_raytracing(void)
{
   typedef int32_t (*caps_fn)(void *, uint32_t, void *, size_t);
   typedef int32_t (*pre_fn)(void *, const rt_pre_params *);
   typedef int32_t (*build_fn)(void *, const rt_build_params *);
   caps_fn caps = (caps_fn)nvapi_QueryInterface(0x85a6c2a0);
   pre_fn pre = (pre_fn)nvapi_QueryInterface(0x8d025b77);
   build_fn build = (build_fn)nvapi_QueryInterface(0xe24ead45);
   CHECK(caps && pre && build);
   void *devvt[75] = {0}, *cmdvt[75] = {0};
   devvt[0] = cmdvt[0] = (void *)rt_qi;
   devvt[2] = cmdvt[2] = (void *)rt_release;
   devvt[63] = (void *)rt_prebuild; cmdvt[72] = (void *)rt_build;
   rt_mock dev = {devvt, 1, 0, 0, 0}, cmd = {cmdvt, 1, 0, 1, 0};
   uint32_t cap = 99;
   for (uint32_t i = 0; i < 7; i++) { cap = 99; CHECK(caps(&dev, i, &cap, 4) == 0 && !cap); }
   CHECK(caps(NULL, 0, &cap, 4) == -5 && caps(&dev, 0, NULL, 4) == -5);
   CHECK(caps(&dev, 7, &cap, 4) == -5 && caps(&dev, 0, &cap, 3) == -5);
   rt_inputs_ex in = { .type = 0, .flags = 4, .count = 0x80, .stride = 0x68 };
   rt_info info = {1, 1, 1};
   rt_pre_params pp = {0x10018, &in, &info};
   rt_desc_ex desc = { .dest = 11, .source = 22, .scratch = 33 };
   uint64_t post = 42;
   rt_build_params bp = {0x10020, &desc, 1, &post};
   rt_expected_type = 0; rt_expected_count = 0x80; rt_expected_layout = 0; rt_expected_instances = 0;
   CHECK(pre(&dev, &pp) == 0 && info.result == 4096 && info.scratch == 1024 && info.update == 512);
   rt_expected_post = &post;
   const uint32_t unused_layouts[] = {1, 0xdeadbeef};
   for (unsigned i = 0; i < 2; i++) {
      in.layout = unused_layouts[i];
      desc.inputs = in;
      CHECK(pre(&dev, &pp) == 0);
      CHECK(build(&cmd, &bp) == 0);
   }
   CHECK(pre(NULL, &pp) == -5 && pre(&dev, NULL) == -5);
   pp.version = 0; CHECK(pre(&dev, &pp) == -9); pp.version = 0x10018;
   CHECK(build(NULL, &bp) == -5 && build(&cmd, NULL) == -5);
   bp.version = 0; CHECK(build(&cmd, &bp) == -9); bp.version = 0x10020;
   bp.post = NULL; CHECK(build(&cmd, &bp) == -5); bp.post = &post;
   dev.fail = 1; CHECK(pre(&dev, &pp) == -1); dev.fail = 0;
   cmd.fail = 1; CHECK(build(&cmd, &bp) == -1); cmd.fail = 0;
   uint8_t storage[20][0xa8]; const void *ptrs[20];
   rt_expected_type = 1; rt_expected_layout = 0; rt_expected_post = &post;
   for (unsigned mode = 0; mode < 3; mode++) {
      uint32_t stride = mode == 1 ? 0xa8 : 0x68, count = mode == 1 ? 20 : 2;
      uint8_t *base = &storage[0][0]; memset(storage, 0x5a, sizeof(storage));
      for (uint32_t i = 0; i < count; i++) {
         uint8_t *g = base + i * stride; uint32_t type = i % 2, flags = 0xff;
         memcpy(g, &type, 4); memcpy(g + 4, &flags, 4); ptrs[i] = g; rt_expected_geoms[i] = g;
      }
      in.type = 1; in.flags = 0x1c4; in.count = count; in.layout = mode == 2; in.stride = stride;
      if (in.layout) in.ptrs = ptrs; else in.geoms = base;
      rt_expected_count = count; desc.inputs = in;
      CHECK(pre(&dev, &pp) == 0 && info.result == 4096);
      CHECK(build(&cmd, &bp) == 0);
   }
   in.layout = 0; in.stride = 55; in.geoms = storage;
   CHECK(pre(&dev, &pp) == -5); desc.inputs = in; CHECK(build(&cmd, &bp) == -5);
   in.stride = 0x68; uint32_t bad = 2; memcpy(storage, &bad, 4);
   CHECK(pre(&dev, &pp) == -5); desc.inputs = in; CHECK(build(&cmd, &bp) == -5);
   in.layout = 1; in.ptrs = ptrs; ptrs[0] = NULL;
   CHECK(pre(&dev, &pp) == -5); desc.inputs = in; CHECK(build(&cmd, &bp) == -5);
   CHECK(dev.refs == 1 && cmd.refs == 1 && dev.calls == 6 && cmd.calls == 5);
}

typedef struct {
   void **vtable;
   unsigned indexed_calls;
   unsigned instanced_calls;
   void *last_buffer;
   uint32_t offsets[8];
} d3d11_draw_mock;

static void
mock_draw_indexed_indirect(void *self, void *buffer, uint32_t offset)
{
   d3d11_draw_mock *m = self;
   CHECK(m->indexed_calls < 8);
   m->last_buffer = buffer;
   m->offsets[m->indexed_calls++] = offset;
}

static void
mock_draw_instanced_indirect(void *self, void *buffer, uint32_t offset)
{
   d3d11_draw_mock *m = self;
   CHECK(m->instanced_calls < 8);
   m->last_buffer = buffer;
   m->offsets[m->instanced_calls++] = offset;
}

static void
test_d3d11_extensions(void)
{
   typedef int32_t (*multi_draw_fn)(void *, uint32_t, void *, uint32_t, uint32_t);
   typedef int32_t (*uav_overlap_fn)(void *);
   multi_draw_fn draw_indexed = (multi_draw_fn)nvapi_QueryInterface(0x59e890f9);
   multi_draw_fn draw_instanced = (multi_draw_fn)nvapi_QueryInterface(0xd4e26bbf);
   uav_overlap_fn begin_uav = (uav_overlap_fn)nvapi_QueryInterface(0x65b93ca8);
   uav_overlap_fn end_uav = (uav_overlap_fn)nvapi_QueryInterface(0x2216a357);
   CHECK(draw_indexed && draw_instanced && begin_uav && end_uav);

   void *vtbl[41] = {0};
   vtbl[39] = (void *)mock_draw_indexed_indirect;
   vtbl[40] = (void *)mock_draw_instanced_indirect;
   d3d11_draw_mock ctx = { .vtable = vtbl };
   int dummy_buf = 0;

   /* Argument validation and zero-count no-op. */
   CHECK(draw_indexed(NULL, 1, &dummy_buf, 0, 20) == -5);
   CHECK(draw_indexed(&ctx, 1, NULL, 0, 20) == -5);
   CHECK(draw_indexed(&ctx, 0, &dummy_buf, 16, 20) == 0 && ctx.indexed_calls == 0);
   CHECK(draw_indexed(&ctx, 3, &dummy_buf, 0xfffffff0u, 16) == -5 && ctx.indexed_calls == 0);

   /* Indexed multi-draw forwards drawCount calls to slot 39 with offset + i * stride. */
   CHECK(draw_indexed(&ctx, 3, &dummy_buf, 16, 20) == 0);
   CHECK(ctx.indexed_calls == 3 && ctx.last_buffer == &dummy_buf);
   CHECK(ctx.offsets[0] == 16 && ctx.offsets[1] == 36 && ctx.offsets[2] == 56);

   /* Non-indexed multi-draw forwards drawCount calls to slot 40. */
   memset(ctx.offsets, 0, sizeof(ctx.offsets));
   ctx.last_buffer = NULL;
   CHECK(draw_instanced(&ctx, 2, &dummy_buf, 8, 16) == 0);
   CHECK(ctx.instanced_calls == 2 && ctx.last_buffer == &dummy_buf);
   CHECK(ctx.offsets[0] == 8 && ctx.offsets[1] == 24);

   /* UAV overlap hints validate non-null pointer and succeed. */
   CHECK(begin_uav(NULL) == -5 && end_uav(NULL) == -5);
   CHECK(begin_uav(&ctx) == 0 && end_uav(&ctx) == 0);
}

int
main()
{
   make_sysdir();
   test_desc_spoof();
   test_visibility_gates();
   test_nvapi();
   test_raytracing();
   test_d3d11_extensions();
   test_nvapi_extra();
   test_reflex();
   test_kmt();
   test_registry_lifecycle();
   clear_env();
   printf("ngx_identity_test: PASS\n");
   return 0;
}
