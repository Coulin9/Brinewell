#include <stdio.h>
#include <stdlib.h>
#include <windows.h>

#define NPT_SHADER_CACHE_TEST
#include "../npt_d3d12_shader_identifier.c"
#include "../npt_d3d12_dxr.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

static _Atomic unsigned calls;
void *npt_com_family_aux(void *self, void (*destroy)(void *))
{
   struct npt_com_base *com = self;
   return com && com->aux_destroy == destroy ? com->aux : NULL;
}
bool npt_client_ID3D12StateObjectProperties_FetchShaderIdentifier(
   void *self, const WCHAR *name, uint8_t out[32])
{
   (void)self;
   atomic_fetch_add(&calls, 1);
   if (name[0] == 'X') return false;
   memset(out, name[0], 32);
   return true;
}
struct query { struct npt_com_base *props; const WCHAR *name; void *result; };
static DWORD WINAPI query_thread(void *arg)
{
   struct query *q = arg;
   q->result = shader_identifier_get(q->props, q->name);
   return 0;
}
static void test_state_object_validation(void)
{
   D3D12_STATE_SUBOBJECT subs[3] = {0}, outside = {0};
   D3D12_STATE_OBJECT_DESC desc = {0};
   D3D12_SUBOBJECT_TO_EXPORTS_ASSOCIATION assoc = {0};
   D3D12_GENERIC_PROGRAM_DESC prog = {0};
   const D3D12_STATE_SUBOBJECT *refs[] = { &subs[0] };
   CHECK(!npt_d3d12_validate_state_object_desc(NULL));
   desc.NumSubobjects = 3;
   CHECK(!npt_d3d12_validate_state_object_desc(&desc));
   desc.pSubobjects = subs;
   D3D12_STATE_OBJECT_CONFIG config = {0};
   CHECK(!npt_d3d12_validate_state_object_desc(&desc));
   subs[0].pDesc = subs[1].pDesc = subs[2].pDesc = &config;
   subs[0].Type = (D3D12_STATE_SUBOBJECT_TYPE)0x7fffffff;
   CHECK(!npt_d3d12_validate_state_object_desc(&desc));
   D3D12_DXIL_LIBRARY_DESC lib = {0};
   lib.NumExports = 1;
   subs[0].Type = D3D12_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY;
   subs[0].pDesc = &lib;
   CHECK(!npt_d3d12_validate_state_object_desc(&desc));
   D3D12_EXISTING_COLLECTION_DESC collection = {0};
   subs[0].Type = D3D12_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION;
   subs[0].pDesc = &collection;
   CHECK(!npt_d3d12_validate_state_object_desc(&desc));
   collection.pExistingCollection = (ID3D12StateObject *)&config;
   collection.NumExports = 1;
   CHECK(!npt_d3d12_validate_state_object_desc(&desc));
   D3D12_DXIL_SUBOBJECT_TO_EXPORTS_ASSOCIATION invalid_dxil_assoc = {0};
   invalid_dxil_assoc.NumExports = 1;
   subs[0].Type = D3D12_STATE_SUBOBJECT_TYPE_DXIL_SUBOBJECT_TO_EXPORTS_ASSOCIATION;
   subs[0].pDesc = &invalid_dxil_assoc;
   CHECK(!npt_d3d12_validate_state_object_desc(&desc));
   subs[0].Type = D3D12_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG;
   subs[0].pDesc = &config;
   subs[1].pDesc = NULL;
   subs[1].Type = D3D12_STATE_SUBOBJECT_TYPE_SUBOBJECT_TO_EXPORTS_ASSOCIATION;
   CHECK(!npt_d3d12_validate_state_object_desc(&desc));
   subs[1].pDesc = &assoc;
   CHECK(!npt_d3d12_validate_state_object_desc(&desc));
   assoc.pSubobjectToAssociate = &outside;
   CHECK(!npt_d3d12_validate_state_object_desc(&desc));
   assoc.pSubobjectToAssociate = &subs[1];
   CHECK(!npt_d3d12_validate_state_object_desc(&desc));
   assoc.pSubobjectToAssociate = &subs[0];
   CHECK(npt_d3d12_validate_state_object_desc(&desc));
   assoc.pSubobjectToAssociate = &subs[2];
   CHECK(npt_d3d12_validate_state_object_desc(&desc));
   subs[2].Type = D3D12_STATE_SUBOBJECT_TYPE_DXIL_SUBOBJECT_TO_EXPORTS_ASSOCIATION;
   CHECK(!npt_d3d12_validate_state_object_desc(&desc));
   subs[2].Type = D3D12_STATE_SUBOBJECT_TYPE_SUBOBJECT_TO_EXPORTS_ASSOCIATION;
   CHECK(!npt_d3d12_validate_state_object_desc(&desc));
   subs[2].Type = D3D12_STATE_SUBOBJECT_TYPE_GENERIC_PROGRAM;
   subs[2].pDesc = &prog;
   assoc.pSubobjectToAssociate = &subs[0];
   prog.NumSubobjects = 1;
   CHECK(!npt_d3d12_validate_state_object_desc(&desc));
   prog.ppSubobjects = refs;
   CHECK(npt_d3d12_validate_state_object_desc(&desc));
   refs[0] = &subs[1];
   CHECK(!npt_d3d12_validate_state_object_desc(&desc));
   D3D12_DXIL_SUBOBJECT_TO_EXPORTS_ASSOCIATION dxil_assoc = {0};
   subs[1].Type = D3D12_STATE_SUBOBJECT_TYPE_DXIL_SUBOBJECT_TO_EXPORTS_ASSOCIATION;
   subs[1].pDesc = &dxil_assoc;
   CHECK(!npt_d3d12_validate_state_object_desc(&desc));
   subs[1].Type = D3D12_STATE_SUBOBJECT_TYPE_SUBOBJECT_TO_EXPORTS_ASSOCIATION;
   subs[1].pDesc = &assoc;
   refs[0] = &subs[2];
   CHECK(!npt_d3d12_validate_state_object_desc(&desc));
   refs[0] = &outside;
   CHECK(!npt_d3d12_validate_state_object_desc(&desc));
   refs[0] = NULL;
   CHECK(!npt_d3d12_validate_state_object_desc(&desc));
   prog.NumSubobjects = 0;
   prog.NumExports = 1;
   CHECK(!npt_d3d12_validate_state_object_desc(&desc));
   prog.NumExports = 0;
   assoc.NumExports = 1;
   CHECK(!npt_d3d12_validate_state_object_desc(&desc));
}
int main(void)
{
   test_state_object_validation();
   CHECK(npt_d3d12_raytracing_tier(0, D3D12_RAYTRACING_TIER_1_1) == D3D12_RAYTRACING_TIER_NOT_SUPPORTED);
   CHECK(npt_d3d12_raytracing_tier(NPT_CAPS_RAYTRACING, D3D12_RAYTRACING_TIER_1_0) == D3D12_RAYTRACING_TIER_1_0);
   CHECK(npt_d3d12_raytracing_tier(NPT_CAPS_RAYTRACING, (D3D12_RAYTRACING_TIER)12) == D3D12_RAYTRACING_TIER_1_1);
   struct npt_com_base owner = {0}, props = {0};
   owner.aux = calloc(1, sizeof(struct shader_identifier_cache));
   CHECK(owner.aux);
   shader_identifier_cache_init(&owner, NULL, 0);
   props.identity = &owner;
   const WCHAR a[] = {'A', 0}, b[] = {'B', 0}, missing[] = {'X', 0};
   CHECK(!shader_identifier_get(NULL, a));
   CHECK(!shader_identifier_get(&props, NULL));
   CHECK(!shader_identifier_get(&props, missing));
   unsigned before = atomic_load(&calls);
   uint8_t *first = shader_identifier_get(&props, a);
   CHECK(first);
   for (unsigned i = 0; i < 32; ++i)
      CHECK(first[i] == 'A');
   CHECK(shader_identifier_get(&props, a) == first);
   CHECK(atomic_load(&calls) == before + 1);
   struct query q[16]; HANDLE threads[16];
   for (unsigned i = 0; i < 16; ++i) {
      q[i] = (struct query){&props, i & 1 ? a : b, NULL};
      threads[i] = CreateThread(NULL, 0, query_thread, &q[i], 0, NULL);
      CHECK(threads[i]);
   }
   CHECK(WaitForMultipleObjects(16, threads, TRUE, INFINITE) == WAIT_OBJECT_0);
   for (unsigned i = 0; i < 16; ++i) {
      CHECK(q[i].result == (i & 1 ? first : q[0].result));
      CloseHandle(threads[i]);
   }
   CHECK(first[0] == 'A' && ((uint8_t *)q[0].result)[31] == 'B');
   owner.aux_destroy(owner.aux);
   puts("shader identifier cache: PASS");
   return 0;
}
