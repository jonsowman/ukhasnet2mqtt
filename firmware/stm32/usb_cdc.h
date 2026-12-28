#ifndef UKHAS_STM32_USB_CDC_H
#define UKHAS_STM32_USB_CDC_H

#include "hal.h"

void usb_cdc_start(void);
SerialUSBDriver *usb_cdc_sdu(void);

#endif /* UKHAS_STM32_USB_CDC_H */
