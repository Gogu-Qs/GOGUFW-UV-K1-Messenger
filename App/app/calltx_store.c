#include "app/calltx_store.h"
#include "app/messenger_store.h"

uint8_t gCallTxTone;
uint8_t gCallTxVol;

void CALLTX_STORE_Init(void)
{
    MSG_STORE_GetCallTx(&gCallTxTone, &gCallTxVol);
}

void CALLTX_STORE_Save(void)
{
    MSG_STORE_SetCallTx(gCallTxTone, gCallTxVol);
}
