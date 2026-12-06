#ifndef APP_CALLTX_H
#define APP_CALLTX_H

#include <stdbool.h>
#include <stdint.h>
#include "driver/keyboard.h"

extern bool gCallToneTxActive;
void CALLTX_Send(void);
KEY_Code_t CALLTX_Preview(uint8_t tone);
KEY_Code_t CALLTX_PreviewRoger(uint8_t mode);

#endif
