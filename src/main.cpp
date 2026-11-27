#include <switch.h>

int main() {
    appletLockExit();
    while (appletMainLoop()) {
        svcSleepThread(16'000'000ULL);
        break;
    }
    appletUnlockExit();
    return 0;
}
