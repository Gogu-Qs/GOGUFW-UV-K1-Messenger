#ifndef APP_CALLTX_H
#define APP_CALLTX_H

#include <stdbool.h>
#include <stdint.h>

extern bool gCallToneTxActive;
void CALLTX_Send(void);
void CALLTX_Preview(uint8_t tone);
void CALLTX_PreviewRoger(uint8_t mode);

#endif
