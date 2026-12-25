/* stubs.c - what the Linux and Android build does not have (yet). */
#include <windows.h>
/* the Windows Firewall: nothing to open here */
int  mvc2_fw_state(void) { return 1; }
int  mvc2_fw_busy(void) { return 0; }
void mvc2_fw_check(void) {}
void mvc2_fw_open(void) {}
