#include "usbd_gs_winusb.h"

#define U16(value)   (uint8_t)((value) & 0xFFU), (uint8_t)((value) >> 8)
#define WINDOWS_8_1  0x00U, 0x00U, 0x03U, 0x06U

/* wDescriptorType */
#define SET_HEADER            0x00U
#define SUBSET_CONFIGURATION  0x01U
#define SUBSET_FUNCTION       0x02U
#define COMPATIBLE_ID         0x03U
#define REGISTRY_PROPERTY     0x04U
#define REG_MULTI_SZ          0x07U

#define SET_HEADER_SIZE       10U
#define CONFIGURATION_SIZE    8U
#define FUNCTION_SIZE         8U
#define COMPATIBLE_ID_SIZE    20U
#define NAME_SIZE             42U    /* "DeviceInterfaceGUIDs" and its end */
#define GUID_SIZE             80U    /* one GUID, its end, the end of the list */
#define PROPERTY_SIZE         (10U + NAME_SIZE + GUID_SIZE)
#define FEATURES_SIZE         (COMPATIBLE_ID_SIZE + PROPERTY_SIZE)
#define FUNCTION_SUBSET_SIZE  (FUNCTION_SIZE + FEATURES_SIZE)
#define ONE_INTERFACE_SIZE    (SET_HEADER_SIZE + FEATURES_SIZE)
#define TWO_INTERFACES_SIZE   (SET_HEADER_SIZE + CONFIGURATION_SIZE + \
                               2U * FUNCTION_SUBSET_SIZE)

/* Programs find an interface by its GUID. The one of the CAN interface is that
 * of candleLight, which python-can-gs-usb-fd looks for. The interface for
 * trigger recordings needs another one, or that package would take it for a
 * CAN interface as well. */
#define CAN_GUID      u"{c15b4308-04d3-11e6-b3ea-6057189e6443}\0"
#define RECORDS_GUID  u"{cd7bba7e-63aa-4d2e-8c57-df1222a6e727}\0"

typedef struct __attribute__((packed))
{
  uint8_t compatible_id[COMPATIBLE_ID_SIZE];
  uint8_t property_header[8];          /* up to wPropertyNameLength */
  uint16_t name[NAME_SIZE / 2U];
  uint8_t data_length[2];
  uint16_t guid[GUID_SIZE / 2U];
} Features;

typedef struct __attribute__((packed))
{
  uint8_t header[SET_HEADER_SIZE];
  Features features;
} OneInterface;

typedef struct __attribute__((packed))
{
  uint8_t header[SET_HEADER_SIZE];
  uint8_t configuration[CONFIGURATION_SIZE];
  uint8_t can[FUNCTION_SIZE];
  Features can_features;
  uint8_t records[FUNCTION_SIZE];
  Features records_features;
} TwoInterfaces;

_Static_assert(sizeof(OneInterface) == ONE_INTERFACE_SIZE, "descriptor size");
_Static_assert(sizeof(TwoInterfaces) == TWO_INTERFACES_SIZE, "descriptor size");

#define FEATURES(interface_guid) \
{ \
  { U16(COMPATIBLE_ID_SIZE), U16(COMPATIBLE_ID), \
    'W', 'I', 'N', 'U', 'S', 'B', 0U, 0U }, \
  { U16(PROPERTY_SIZE), U16(REGISTRY_PROPERTY), U16(REG_MULTI_SZ), \
    U16(NAME_SIZE) }, \
  u"DeviceInterfaceGUIDs", \
  { U16(GUID_SIZE) }, \
  interface_guid \
}

#define FUNCTION(interface_number) \
  { U16(FUNCTION_SIZE), U16(SUBSET_FUNCTION), (interface_number), 0U, \
    U16(FUNCTION_SUBSET_SIZE) }

/* With one interface Windows treats BA2 as one device, and a set with subsets
 * would be wrong. With two it makes a device of each. */
static const OneInterface one_interface =
{
  { U16(SET_HEADER_SIZE), U16(SET_HEADER), WINDOWS_8_1, U16(ONE_INTERFACE_SIZE) },
  FEATURES(CAN_GUID)
};

static const TwoInterfaces two_interfaces =
{
  { U16(SET_HEADER_SIZE), U16(SET_HEADER), WINDOWS_8_1, U16(TWO_INTERFACES_SIZE) },
  { U16(CONFIGURATION_SIZE), U16(SUBSET_CONFIGURATION), 0U, 0U,
    U16(TWO_INTERFACES_SIZE - SET_HEADER_SIZE) },
  FUNCTION(0U),
  FEATURES(CAN_GUID),
  FUNCTION(1U),
  FEATURES(RECORDS_GUID)
};

#define BOS_SIZE         33U

/* The CubeMX BOS descriptor is not used: it promises link power management,
 * which usbd_conf.c switches off. The long number is the capability "Microsoft
 * OS 2.0", {D8DD60DF-4589-4CC7-9CD2-659D9E648A9F}. */
#define BOS(set_length) \
{ \
  5U, 0x0FU, U16(BOS_SIZE), 1U,        /* one capability */ \
  28U, 0x10U, 0x05U, 0U,               /* platform capability */ \
  0xDFU, 0x60U, 0xDDU, 0xD8U, 0x89U, 0x45U, 0xC7U, 0x4CU, \
  0x9CU, 0xD2U, 0x65U, 0x9DU, 0x9EU, 0x64U, 0x8AU, 0x9FU, \
  WINDOWS_8_1, U16(set_length), GS_WINUSB_REQUEST, \
  0U                                   /* no alternate enumeration */ \
}

static const uint8_t bos_one_interface[BOS_SIZE] = BOS(ONE_INTERFACE_SIZE);
static const uint8_t bos_two_interfaces[BOS_SIZE] = BOS(TWO_INTERFACES_SIZE);

const uint8_t *GS_WinUsb_DescriptorSet(uint8_t interfaces, uint16_t *length)
{
  if (interfaces == 1U)
  {
    *length = sizeof(one_interface);
    return (const uint8_t *)&one_interface;
  }
  *length = sizeof(two_interfaces);
  return (const uint8_t *)&two_interfaces;
}

const uint8_t *GS_WinUsb_Bos(uint8_t interfaces, uint16_t *length)
{
  *length = BOS_SIZE;
  return (interfaces == 1U) ? bos_one_interface : bos_two_interfaces;
}
