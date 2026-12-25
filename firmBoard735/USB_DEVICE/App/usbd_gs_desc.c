#include "usbd_gs_desc.h"

#include "usbd_conf.h"
#include "usbd_ctlreq.h"
#include "usbd_desc.h"
#include "usbd_gs_usb.h"
#include "usbd_gs_winusb.h"

/*
 * 1209:2323 is the gs_usb-compatible identity that the mainline Linux gs_usb
 * driver binds to without a custom rule (same as BA1 USB_test). It is a
 * compatibility identity for this experimental hardware, not a product
 * allocation. The product string tells BA1 and BA2 apart on the host.
 */
#define GS_USB_VID              0x1209U
#define GS_USB_PID              0x2323U
/* Raise it when the descriptors for Windows change: Windows remembers what it
 * read per VID, PID and this number. */
#define GS_USB_BCD_DEVICE       0x0201U
#define GS_USB_MANUFACTURER     "BusAnalizer"
#define GS_USB_PRODUCT          "BusAnalyzerII gs_usb CAN FD"

USBD_DescriptorsTypeDef GS_USB_Desc;

__ALIGN_BEGIN static uint8_t gs_device_desc[USB_LEN_DEV_DESC] __ALIGN_END =
{
  0x12U,                         /* bLength */
  USB_DESC_TYPE_DEVICE,          /* bDescriptorType */
  0x01U, 0x02U,                  /* bcdUSB 2.01: there is a BOS descriptor */
  0x00U,                         /* bDeviceClass: per interface */
  0x00U,                         /* bDeviceSubClass */
  0x00U,                         /* bDeviceProtocol */
  USB_MAX_EP0_SIZE,              /* bMaxPacketSize0 */
  LOBYTE(GS_USB_VID), HIBYTE(GS_USB_VID),
  LOBYTE(GS_USB_PID), HIBYTE(GS_USB_PID),
  LOBYTE(GS_USB_BCD_DEVICE), HIBYTE(GS_USB_BCD_DEVICE),
  USBD_IDX_MFC_STR,
  USBD_IDX_PRODUCT_STR,
  USBD_IDX_SERIAL_STR,
  USBD_MAX_NUM_CONFIGURATION
};

__ALIGN_BEGIN static uint8_t gs_str_desc[64] __ALIGN_END;

static uint8_t *GS_USB_DeviceDescriptor(USBD_SpeedTypeDef speed,
                                        uint16_t *length)
{
  UNUSED(speed);
  *length = sizeof(gs_device_desc);
  return gs_device_desc;
}

static uint8_t *GS_USB_ManufacturerStrDescriptor(USBD_SpeedTypeDef speed,
                                                 uint16_t *length)
{
  UNUSED(speed);
  USBD_GetString((uint8_t *)GS_USB_MANUFACTURER, gs_str_desc, length);
  return gs_str_desc;
}

static uint8_t *GS_USB_ProductStrDescriptor(USBD_SpeedTypeDef speed,
                                            uint16_t *length)
{
  UNUSED(speed);
  USBD_GetString((uint8_t *)GS_USB_PRODUCT, gs_str_desc, length);
  return gs_str_desc;
}

#if (USBD_LPM_ENABLED != 1U)
#error "ST's USB library answers no BOS request without USBD_LPM_ENABLED"
#endif

static uint8_t *GS_USB_BosDescriptor(USBD_SpeedTypeDef speed, uint16_t *length)
{
  UNUSED(speed);
  return (uint8_t *)GS_WinUsb_Bos(GS_USB_INTERFACES, length);
}

void GS_USB_Desc_Init(void)
{
  GS_USB_Desc = HS_Desc;
  GS_USB_Desc.GetDeviceDescriptor = GS_USB_DeviceDescriptor;
  GS_USB_Desc.GetManufacturerStrDescriptor = GS_USB_ManufacturerStrDescriptor;
  GS_USB_Desc.GetProductStrDescriptor = GS_USB_ProductStrDescriptor;
  GS_USB_Desc.GetBOSDescriptor = GS_USB_BosDescriptor;
}
