#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>

#include "../npt_com.h"
#undef NPT_REGISTER_OVERRIDE
#define NPT_REGISTER_OVERRIDE(iface, method, func) ((void)0)
#include "../npt_overrides_event_handles.c"

#define CHECK(x) do { if (!(x)) { \
   fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); \
} } while (0)

struct npt_env npt_env;
void npt_env_init(void) {}
void npt_log_impl(const char *format, ...)
{
   va_list args;
   va_start(args, format);
   vfprintf(stderr, format, args);
   va_end(args);
   SetLastError(0x12345678);
}

static unsigned g_reg_calls;
static unsigned g_unreg_calls;
static uint32_t g_last_unreg_cookie;

void npt_event_budget_register(struct npt_device *dev, void *hEvent,
                               uint32_t *out_cookie)
{
   (void)dev; (void)hEvent;
   g_reg_calls++;
   if (out_cookie)
      *out_cookie = 100u + g_reg_calls;
}

void npt_event_budget_unregister(struct npt_device *dev, uint32_t cookie)
{
   (void)dev;
   g_unreg_calls++;
   g_last_unreg_cookie = cookie;
}

int main(void)
{
   HANDLE first = CreateEventW(NULL, TRUE, FALSE, NULL);
   HANDLE second = CreateEventW(NULL, TRUE, FALSE, NULL);
   DWORD a = 0, b = 0;
   CHECK(first && second);
   npt_env.debug = NPT_DEBUG_API_TRACE;
   SetLastError(0x87654321);
   CHECK(adp3_RegisterVideoMemoryBudgetChangeNotificationEvent_override(NULL, NULL, &a) == NPT_E_INVALIDARG);
   CHECK(GetLastError() == 0x87654321);
   SetLastError(0x87654321);
   CHECK(adp3_RegisterVideoMemoryBudgetChangeNotificationEvent_override(NULL, first, NULL) == NPT_E_INVALIDARG);
   CHECK(GetLastError() == 0x87654321);
   DWORD invalid_cookie = 0;
   DWORD next = atomic_load(&budget_cookie_next);
   CHECK(adp3_RegisterVideoMemoryBudgetChangeNotificationEvent_override(NULL, (HANDLE)(uintptr_t)0xdeadbeef, &invalid_cookie) == NPT_E_INVALIDARG);
   CHECK(invalid_cookie == 0);
   CHECK(atomic_load(&budget_cookie_next) == next);
   CHECK(WaitForSingleObject(first, 0) == WAIT_TIMEOUT);
   SetLastError(0x87654321);
   CHECK(adp3_RegisterVideoMemoryBudgetChangeNotificationEvent_override(NULL, first, &a) == NPT_S_OK);
   CHECK(GetLastError() == 0x87654321);
   CHECK(WaitForSingleObject(first, 0) == WAIT_OBJECT_0);
   CHECK(WaitForSingleObject(second, 0) == WAIT_TIMEOUT);
   CHECK(adp3_RegisterVideoMemoryBudgetChangeNotificationEvent_override(NULL, second, &b) == NPT_S_OK);
   CHECK(WaitForSingleObject(second, 0) == WAIT_OBJECT_0);
   CHECK(a != 0 && b != 0 && a != b);
   SetLastError(0x87654321);
   adp3_UnregisterVideoMemoryBudgetChangeNotification_override(NULL, a);
   CHECK(GetLastError() == 0x87654321);
   adp3_UnregisterVideoMemoryBudgetChangeNotification_override(NULL, b);
   atomic_store(&budget_cookie_next, UINT32_MAX);
   CHECK(adp3_RegisterVideoMemoryBudgetChangeNotificationEvent_override(NULL, first, &a) == NPT_S_OK);
   CHECK(a == UINT32_MAX);
   CHECK(adp3_RegisterVideoMemoryBudgetChangeNotificationEvent_override(NULL, second, &b) == NPT_S_OK);
   CHECK(b == 1);

   /* Non-NULL adapter routes standing registration through dev->event. */
   struct npt_com_base fake_adp;
   memset(&fake_adp, 0, sizeof(fake_adp));
   DWORD c = 0;
   ResetEvent(first);
   SetLastError(0x87654321);
   CHECK(adp3_RegisterVideoMemoryBudgetChangeNotificationEvent_override(&fake_adp, first, &c) == NPT_S_OK);
   CHECK(GetLastError() == 0x87654321);
   CHECK(WaitForSingleObject(first, 0) == WAIT_OBJECT_0);
   CHECK(g_reg_calls == 1 && c == 101u);
   SetLastError(0x87654321);
   adp3_UnregisterVideoMemoryBudgetChangeNotification_override(&fake_adp, c);
   CHECK(GetLastError() == 0x87654321);
   CHECK(g_unreg_calls == 1 && g_last_unreg_cookie == 101u);

   CHECK(CloseHandle(first));
   CHECK(CloseHandle(second));
   puts("PASS budget event notification");
   return 0;
}
