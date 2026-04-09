#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

// Basic UEFI types
typedef uint64_t UINTN;
typedef int64_t  INTN;
typedef uint64_t EFI_STATUS;
typedef void*    EFI_HANDLE;
typedef void*    EFI_EVENT;
typedef uint16_t CHAR16;

#define EFI_SUCCESS 0
#define EFI_NOT_READY 0x8000000000000006ULL

#define IN
#define OUT
#define OPTIONAL
#define EFIAPI __attribute__((ms_abi))

// GUIDs
typedef struct {
    uint32_t Data1;
    uint16_t Data2;
    uint16_t Data3;
    uint8_t  Data4[8];
} EFI_GUID;

// Forward declarations
typedef struct EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL;
typedef struct EFI_SIMPLE_TEXT_INPUT_PROTOCOL EFI_SIMPLE_TEXT_INPUT_PROTOCOL;

// Key data
typedef struct {
    uint16_t ScanCode;
    CHAR16   UnicodeChar;
} EFI_INPUT_KEY;

// Text Input Protocol
struct EFI_SIMPLE_TEXT_INPUT_PROTOCOL {
    EFI_STATUS (EFIAPI *Reset)(EFI_SIMPLE_TEXT_INPUT_PROTOCOL *This, bool ExtendedVerification);
    EFI_STATUS (EFIAPI *ReadKeyStroke)(EFI_SIMPLE_TEXT_INPUT_PROTOCOL *This, EFI_INPUT_KEY *Key);
    EFI_EVENT  WaitForKey;
};

// Text Output Protocol
struct EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL {
    EFI_STATUS (EFIAPI *Reset)(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This, bool ExtendedVerification);
    EFI_STATUS (EFIAPI *OutputString)(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This, CHAR16 *String);
    EFI_STATUS (EFIAPI *TestString)(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This, CHAR16 *String);
    EFI_STATUS (EFIAPI *QueryMode)(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This, UINTN ModeNumber, UINTN *Columns, UINTN *Rows);
    EFI_STATUS (EFIAPI *SetMode)(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This, UINTN ModeNumber);
    EFI_STATUS (EFIAPI *SetAttribute)(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This, UINTN Attribute);
    EFI_STATUS (EFIAPI *ClearScreen)(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This);
    EFI_STATUS (EFIAPI *SetCursorPosition)(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This, UINTN Column, UINTN Row);
    EFI_STATUS (EFIAPI *EnableCursor)(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This, bool Visible);
    void *Mode;
};

// Simple Pointer Protocol (relative mouse)
typedef struct { int32_t RelX, RelY, RelZ; bool LeftButton, RightButton; } EFI_SIMPLE_POINTER_STATE;
typedef struct { uint64_t ResX, ResY, ResZ; bool LeftButton, RightButton; } EFI_SIMPLE_POINTER_MODE;
typedef struct EFI_SIMPLE_POINTER_PROTOCOL EFI_SIMPLE_POINTER_PROTOCOL;
struct EFI_SIMPLE_POINTER_PROTOCOL {
    EFI_STATUS (EFIAPI *Reset)(EFI_SIMPLE_POINTER_PROTOCOL *This, bool ExtendedVerification);
    EFI_STATUS (EFIAPI *GetState)(EFI_SIMPLE_POINTER_PROTOCOL *This, EFI_SIMPLE_POINTER_STATE *State);
    EFI_EVENT WaitForInput;
    EFI_SIMPLE_POINTER_MODE *Mode;
};
#define EFI_SIMPLE_POINTER_PROTOCOL_GUID \
    {0x31878C87, 0x0B75, 0x11D5, {0x9A,0x4F,0x00,0x90,0x27,0x3F,0xC1,0x4D}}

// Absolute Pointer Protocol (touchpad/tablet)
typedef struct { uint64_t CurrentX, CurrentY, CurrentZ; uint32_t ActiveButtons; } EFI_ABSOLUTE_POINTER_STATE;
typedef struct {
    uint64_t AbsoluteMinX, AbsoluteMinY, AbsoluteMinZ;
    uint64_t AbsoluteMaxX, AbsoluteMaxY, AbsoluteMaxZ;
    uint32_t Attributes;
} EFI_ABSOLUTE_POINTER_MODE;
typedef struct EFI_ABSOLUTE_POINTER_PROTOCOL EFI_ABSOLUTE_POINTER_PROTOCOL;
struct EFI_ABSOLUTE_POINTER_PROTOCOL {
    EFI_STATUS (EFIAPI *Reset)(EFI_ABSOLUTE_POINTER_PROTOCOL *This, bool ExtendedVerification);
    EFI_STATUS (EFIAPI *GetState)(EFI_ABSOLUTE_POINTER_PROTOCOL *This, EFI_ABSOLUTE_POINTER_STATE *State);
    EFI_EVENT WaitForInput;
    EFI_ABSOLUTE_POINTER_MODE *Mode;
};
#define EFI_ABSOLUTE_POINTER_PROTOCOL_GUID \
    {0x8860067B, 0xC032, 0x4B61, {0x9B,0x6C,0x03,0xA0,0x48,0x97,0x1E,0x44}}

// GOP
typedef struct {
    uint32_t Version;
    uint32_t HorizontalResolution;
    uint32_t VerticalResolution;
    uint32_t PixelFormat;
    uint32_t PixelRedMask, PixelGreenMask, PixelBlueMask, PixelReservedMask;
    uint32_t PixelsPerScanLine;
} EFI_GRAPHICS_OUTPUT_MODE_INFORMATION;

typedef struct {
    uint32_t                             MaxMode;
    uint32_t                             Mode;
    EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *Info;
    UINTN                                SizeOfInfo;
    uint64_t                             FrameBufferBase;
    UINTN                                FrameBufferSize;
} EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE;

typedef struct EFI_GRAPHICS_OUTPUT_PROTOCOL EFI_GRAPHICS_OUTPUT_PROTOCOL;
struct EFI_GRAPHICS_OUTPUT_PROTOCOL {
    EFI_STATUS (EFIAPI *QueryMode)(EFI_GRAPHICS_OUTPUT_PROTOCOL *This, uint32_t ModeNumber, UINTN *SizeOfInfo, EFI_GRAPHICS_OUTPUT_MODE_INFORMATION **Info);
    EFI_STATUS (EFIAPI *SetMode)(EFI_GRAPHICS_OUTPUT_PROTOCOL *This, uint32_t ModeNumber);
    void *Blt;
    EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE *Mode;
};

// Simple File System
typedef struct EFI_FILE_PROTOCOL EFI_FILE_PROTOCOL;
struct EFI_FILE_PROTOCOL {
    uint64_t Revision;
    EFI_STATUS (EFIAPI *Open)(EFI_FILE_PROTOCOL *This, EFI_FILE_PROTOCOL **NewHandle, CHAR16 *FileName, uint64_t OpenMode, uint64_t Attributes);
    EFI_STATUS (EFIAPI *Close)(EFI_FILE_PROTOCOL *This);
    EFI_STATUS (EFIAPI *Delete)(EFI_FILE_PROTOCOL *This);
    EFI_STATUS (EFIAPI *Read)(EFI_FILE_PROTOCOL *This, UINTN *BufferSize, void *Buffer);
    EFI_STATUS (EFIAPI *Write)(EFI_FILE_PROTOCOL *This, UINTN *BufferSize, void *Buffer);
    EFI_STATUS (EFIAPI *GetPosition)(EFI_FILE_PROTOCOL *This, uint64_t *Position);
    EFI_STATUS (EFIAPI *SetPosition)(EFI_FILE_PROTOCOL *This, uint64_t Position);
    void *GetInfo;
    void *SetInfo;
    EFI_STATUS (EFIAPI *Flush)(EFI_FILE_PROTOCOL *This);
};

#define EFI_FILE_MODE_READ   0x0000000000000001ULL
#define EFI_FILE_MODE_WRITE  0x0000000000000002ULL
#define EFI_FILE_MODE_CREATE 0x8000000000000000ULL

typedef struct EFI_SIMPLE_FILE_SYSTEM_PROTOCOL EFI_SIMPLE_FILE_SYSTEM_PROTOCOL;
struct EFI_SIMPLE_FILE_SYSTEM_PROTOCOL {
    uint64_t Revision;
    EFI_STATUS (EFIAPI *OpenVolume)(EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *This, EFI_FILE_PROTOCOL **Root);
};

// Loaded Image Protocol (for setting load options / command line)
typedef struct {
    uint32_t Revision;
    uint32_t _pad;
    EFI_HANDLE ParentHandle;
    void *SystemTable;
    EFI_HANDLE DeviceHandle;
    void *FilePath;
    void *Reserved;
    uint32_t LoadOptionsSize;
    uint32_t _pad2;
    void *LoadOptions;
    void *ImageBase;
    uint64_t ImageSize;
    uint32_t ImageCodeType;
    uint32_t ImageDataType;
    void *Unload;
} EFI_LOADED_IMAGE_PROTOCOL;

#define EFI_LOADED_IMAGE_PROTOCOL_GUID \
    {0x5B1B31A1, 0x9562, 0x11D2, {0x8E,0x3F,0x00,0xA0,0xC9,0x69,0x72,0x3B}}

// Device Path Protocol
typedef struct {
    uint8_t Type;
    uint8_t SubType;
    uint8_t Length[2];
} EFI_DEVICE_PATH;

#define EFI_DEVICE_PATH_PROTOCOL_GUID \
    {0x09576E91, 0x6D3F, 0x11D2, {0x8E,0x39,0x00,0xA0,0xC9,0x69,0x72,0x3B}}

// LOAD_FILE2 Protocol (used by Linux EFI stub to load initrd)
typedef struct EFI_LOAD_FILE2_PROTOCOL EFI_LOAD_FILE2_PROTOCOL;
struct EFI_LOAD_FILE2_PROTOCOL {
    EFI_STATUS (EFIAPI *LoadFile)(
        EFI_LOAD_FILE2_PROTOCOL *This,
        EFI_DEVICE_PATH *FilePath,
        bool BootPolicy,
        UINTN *BufferSize,
        void *Buffer
    );
};

#define EFI_LOAD_FILE2_PROTOCOL_GUID \
    {0x4006C0C1, 0xFCB3, 0x4136, {0x80,0x92,0x9C,0x94,0x69,0x33,0x13,0x41}}

// Linux initrd vendor media device path GUID
#define LINUX_EFI_INITRD_MEDIA_GUID \
    {0x5568E427, 0x68FC, 0x4F3D, {0xAC,0x74,0xCA,0x55,0x52,0x31,0xCC,0x68}}

// InstallMultipleProtocolInterfaces
// (in BootServices but we need its specific signature)

// EFI Time
typedef struct {
    uint16_t Year;
    uint8_t  Month;
    uint8_t  Day;
    uint8_t  Hour;
    uint8_t  Minute;
    uint8_t  Second;
    uint8_t  Pad1;
    uint32_t Nanosecond;
    int16_t  TimeZone;
    uint8_t  Daylight;
    uint8_t  Pad2;
} EFI_TIME;

// Memory map types (must be before Boot Services)
typedef struct {
    uint32_t Type;
    uint64_t PhysicalStart;
    uint64_t VirtualStart;
    uint64_t NumberOfPages;
    uint64_t Attribute;
} EFI_MEMORY_DESCRIPTOR;

// Runtime Services
typedef struct {
    char _hdr[24];
    EFI_STATUS (EFIAPI *GetTime)(EFI_TIME *Time, void *Capabilities);      // 24
    void *SetTime;                                                           // 32
    void *GetWakeupTime;                                                     // 40
    void *SetWakeupTime;                                                     // 48
    void *SetVirtualAddressMap;                                              // 56
    void *ConvertPointer;                                                    // 64
    EFI_STATUS (EFIAPI *GetVariable)(CHAR16 *Name, EFI_GUID *Guid, uint32_t *Attributes, UINTN *DataSize, void *Data); // 72
    EFI_STATUS (EFIAPI *GetNextVariableName)(UINTN *NameSize, CHAR16 *Name, EFI_GUID *Guid); // 80
    EFI_STATUS (EFIAPI *SetVariable)(CHAR16 *Name, EFI_GUID *Guid, uint32_t Attributes, UINTN DataSize, void *Data); // 88
} EFI_RUNTIME_SERVICES;

#define EFI_VARIABLE_NON_VOLATILE          0x00000001
#define EFI_VARIABLE_BOOTSERVICE_ACCESS    0x00000002
#define EFI_VARIABLE_RUNTIME_ACCESS        0x00000004

// Boot Services (only the functions we use)
typedef struct {
    char _hdr[24];                          // 0: Table header
    void *RaiseTPL;                         // 24
    void *RestoreTPL;                       // 32
    EFI_STATUS (EFIAPI *AllocatePages)(UINTN Type, UINTN MemoryType, UINTN Pages, uint64_t *Memory); // 40
    void *FreePages;                        // 48
    EFI_STATUS (EFIAPI *GetMemoryMap)(UINTN *MemoryMapSize, EFI_MEMORY_DESCRIPTOR *MemoryMap, UINTN *MapKey, UINTN *DescriptorSize, uint32_t *DescriptorVersion); // 56
    EFI_STATUS (EFIAPI *AllocatePool)(UINTN PoolType, UINTN Size, void **Buffer); // 64
    EFI_STATUS (EFIAPI *FreePool)(void *Buffer);                         // 72
    EFI_STATUS (EFIAPI *CreateEvent)(uint32_t Type, UINTN NotifyTpl, void *NotifyFunction, void *NotifyContext, EFI_EVENT *Event); // 80
    void *SetTimer;                         // 88
    void *WaitForEvent;                     // 96
    void *SignalEvent;                      // 104
    EFI_STATUS (EFIAPI *CloseEvent)(EFI_EVENT Event);  // 112
    void *CheckEvent;                       // 120
    EFI_STATUS (EFIAPI *InstallProtocolInterface)(EFI_HANDLE *Handle, EFI_GUID *Protocol, UINTN InterfaceType, void *Interface); // 128
    void *ReinstallProtocolInterface;       // 136
    void *UninstallProtocolInterface;       // 144
    EFI_STATUS (EFIAPI *HandleProtocol)(EFI_HANDLE Handle, EFI_GUID *Protocol, void **Interface); // 152
    void *Reserved;                         // 160
    void *RegisterProtocolNotify;           // 168
    void *LocateHandle;                     // 176
    void *LocateDevicePath;                 // 184
    void *InstallConfigurationTable;        // 192
    EFI_STATUS (EFIAPI *LoadImage)(bool BootPolicy, EFI_HANDLE ParentImageHandle, void *DevicePath, void *SourceBuffer, UINTN SourceSize, EFI_HANDLE *ImageHandle); // 200
    EFI_STATUS (EFIAPI *StartImage)(EFI_HANDLE ImageHandle, UINTN *ExitDataSize, CHAR16 **ExitData); // 208
    void *Exit;                             // 216
    void *UnloadImage;                      // 224
    EFI_STATUS (EFIAPI *ExitBootServices)(EFI_HANDLE ImageHandle, UINTN MapKey); // 232
    void *GetNextMonotonicCount;            // 240
    EFI_STATUS (EFIAPI *Stall)(UINTN Microseconds); // 248
    void *SetWatchdogTimer;                 // 256
    EFI_STATUS (EFIAPI *ConnectController)(EFI_HANDLE ControllerHandle, EFI_HANDLE *DriverImageHandle, void *RemainingDevicePath, bool Recursive); // 264
    EFI_STATUS (EFIAPI *DisconnectController)(EFI_HANDLE ControllerHandle, EFI_HANDLE DriverImageHandle, EFI_HANDLE ChildHandle); // 272
    void *OpenProtocol;                     // 280
    void *CloseProtocol;                    // 288
    void *OpenProtocolInformation;          // 296
    void *ProtocolsPerHandle;               // 304
    EFI_STATUS (EFIAPI *LocateHandleBuffer)(UINTN SearchType, EFI_GUID *Protocol, void *SearchKey, UINTN *NoHandles, EFI_HANDLE **Buffer); // 312
    EFI_STATUS (EFIAPI *LocateProtocol)(EFI_GUID *Protocol, void *Registration, void **Interface); // 320
} EFI_BOOT_SERVICES;

// System Table
typedef struct {
    char _hdr[24];                                  // 0
    CHAR16 *FirmwareVendor;                         // 24
    uint32_t FirmwareRevision;                      // 32
    uint32_t _pad;                                  // 36
    EFI_HANDLE ConsoleInHandle;                     // 40
    EFI_SIMPLE_TEXT_INPUT_PROTOCOL *ConIn;           // 48
    EFI_HANDLE ConsoleOutHandle;                    // 56
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *ConOut;         // 64
    EFI_HANDLE StandardErrorHandle;                 // 72
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *StdErr;         // 80
    EFI_RUNTIME_SERVICES *RuntimeServices;          // 88
    EFI_BOOT_SERVICES *BootServices;                // 96
} EFI_SYSTEM_TABLE;

// Well-known GUIDs
#define EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID \
    {0x964E5B22, 0x6459, 0x11D2, {0x8E,0x39,0x00,0xA0,0xC9,0x69,0x72,0x3B}}
#define EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID \
    {0x9042A9DE, 0x23DC, 0x4A38, {0x96,0xFB,0x7A,0xDE,0xD0,0x80,0x51,0x6A}}
#define EFI_GLOBAL_VARIABLE_GUID \
    {0x8BE4DF61, 0x93CA, 0x11D2, {0xAA,0x0D,0x00,0xE0,0x98,0x03,0x2B,0x8C}}

#define EFI_BUFFER_TOO_SMALL 0x8000000000000005ULL

// Block I/O Protocol
typedef struct EFI_BLOCK_IO_PROTOCOL EFI_BLOCK_IO_PROTOCOL;
typedef struct {
    uint32_t Revision;
    uint32_t MediaId;
    bool     RemovableMedia;
    bool     MediaPresent;
    bool     LogicalPartition;
    bool     ReadOnly;
    bool     WriteCaching;
    uint8_t  _pad[3];
    uint32_t BlockSize;
    uint32_t IoAlign;
    uint64_t LastBlock;
} EFI_BLOCK_IO_MEDIA;

struct EFI_BLOCK_IO_PROTOCOL {
    uint64_t          Revision;
    EFI_BLOCK_IO_MEDIA *Media;
    EFI_STATUS (EFIAPI *Reset)(EFI_BLOCK_IO_PROTOCOL *This, bool ExtendedVerification);
    EFI_STATUS (EFIAPI *ReadBlocks)(EFI_BLOCK_IO_PROTOCOL *This, uint32_t MediaId, uint64_t LBA, UINTN BufferSize, void *Buffer);
    void *WriteBlocks;
    void *FlushBlocks;
};

#define EFI_BLOCK_IO_PROTOCOL_GUID \
    {0x964E5B21, 0x6459, 0x11D2, {0x8E,0x39,0x00,0xA0,0xC9,0x69,0x72,0x3B}}

// USB IO Protocol
typedef struct {
    uint8_t  Length;
    uint8_t  DescriptorType;
    uint16_t BcdUSB;
    uint8_t  DeviceClass;
    uint8_t  DeviceSubClass;
    uint8_t  DeviceProtocol;
    uint8_t  MaxPacketSize0;
    uint16_t IdVendor;
    uint16_t IdProduct;
    uint16_t BcdDevice;
    uint8_t  StrManufacturer;
    uint8_t  StrProduct;
    uint8_t  StrSerialNumber;
    uint8_t  NumConfigurations;
} EFI_USB_DEVICE_DESCRIPTOR;

typedef struct {
    uint8_t  Length;
    uint8_t  DescriptorType;
    uint8_t  InterfaceNumber;
    uint8_t  AlternateSetting;
    uint8_t  NumEndpoints;
    uint8_t  InterfaceClass;
    uint8_t  InterfaceSubClass;
    uint8_t  InterfaceProtocol;
    uint8_t  Interface;
} EFI_USB_INTERFACE_DESCRIPTOR;

typedef struct EFI_USB_IO_PROTOCOL EFI_USB_IO_PROTOCOL;
struct EFI_USB_IO_PROTOCOL {
    void *UsbControlTransfer;           // 0
    void *UsbBulkTransfer;              // 8
    void *UsbAsyncInterruptTransfer;    // 16
    void *UsbSyncInterruptTransfer;     // 24
    void *UsbIsochronousTransfer;       // 32
    void *UsbAsyncIsochronousTransfer;  // 40
    EFI_STATUS (EFIAPI *UsbGetDeviceDescriptor)(EFI_USB_IO_PROTOCOL *This, EFI_USB_DEVICE_DESCRIPTOR *Descriptor);    // 48
    void *UsbGetConfigDescriptor;       // 56
    EFI_STATUS (EFIAPI *UsbGetInterfaceDescriptor)(EFI_USB_IO_PROTOCOL *This, EFI_USB_INTERFACE_DESCRIPTOR *Descriptor); // 64
    void *UsbGetEndpointDescriptor;     // 72
    EFI_STATUS (EFIAPI *UsbGetStringDescriptor)(EFI_USB_IO_PROTOCOL *This, uint16_t LangID, uint8_t StringIndex, CHAR16 **String); // 80
};

#define EFI_USB_IO_PROTOCOL_GUID \
    {0x2B2F68D6, 0x0CD2, 0x44CF, {0x8E,0x8B,0xBB,0xA2,0x0B,0x1B,0x5B,0x75}}

// RAM Disk Protocol
typedef struct EFI_RAM_DISK_PROTOCOL EFI_RAM_DISK_PROTOCOL;
struct EFI_RAM_DISK_PROTOCOL {
    EFI_STATUS (EFIAPI *Register)(
        uint64_t RamDiskBase,
        uint64_t RamDiskSize,
        EFI_GUID *RamDiskType,
        void *ParentDevicePath,
        void **DevicePath       // OUT: created device path
    );
    EFI_STATUS (EFIAPI *Unregister)(void *DevicePath);
};

#define EFI_RAM_DISK_PROTOCOL_GUID \
    {0xAB38A0DF, 0x6873, 0x44A9, {0x87,0xE6,0xD4,0xEB,0x56,0x14,0x84,0x49}}

// RAM disk type GUID: Virtual Disk (raw, shows as Block I/O)
#define EFI_VIRTUAL_DISK_GUID \
    {0x77AB535A, 0x45FC, 0x624B, {0x55,0x60,0xF7,0xB2,0x81,0xD1,0xF9,0x6E}}

// RAM disk type GUID: Virtual CD (ISO image)
#define EFI_VIRTUAL_CD_GUID \
    {0x3D5ABD30, 0x4175, 0x87CE, {0x6D,0x64,0xD2,0xAD,0xE5,0x23,0xC4,0xBB}}

// Simple Network Protocol
typedef struct {
    uint32_t State;
    uint32_t HwAddressSize;
    uint32_t MediaHeaderSize;
    uint32_t MaxPacketSize;
    uint32_t NvRamSize;
    uint32_t NvRamAccessSize;
    uint32_t ReceiveFilterMask;
    uint32_t ReceiveFilterSetting;
    uint32_t MaxMCastFilterCount;
    uint32_t MCastFilterCount;
    uint8_t  MCastFilter[16][32];
    uint8_t  CurrentAddress[32];
    uint8_t  BroadcastAddress[32];
    uint8_t  PermanentAddress[32];
    uint8_t  IfType;
    uint8_t  MacAddressChangeable;
    uint8_t  MultipleTxSupported;
    uint8_t  MediaPresentSupported;
    uint8_t  MediaPresent;
} EFI_SIMPLE_NETWORK_MODE;

typedef struct EFI_SIMPLE_NETWORK_PROTOCOL EFI_SIMPLE_NETWORK_PROTOCOL;
struct EFI_SIMPLE_NETWORK_PROTOCOL {
    uint64_t Revision;
    EFI_STATUS (EFIAPI *Start)(EFI_SIMPLE_NETWORK_PROTOCOL *This);
    EFI_STATUS (EFIAPI *Stop)(EFI_SIMPLE_NETWORK_PROTOCOL *This);
    EFI_STATUS (EFIAPI *Initialize)(EFI_SIMPLE_NETWORK_PROTOCOL *This, UINTN ExtraRxBuf, UINTN ExtraTxBuf);
    void *Reset, *Shutdown, *ReceiveFilters, *StationAddress, *Statistics, *MCastIpToMac, *NvData, *GetStatus, *Transmit, *Receive;
    EFI_EVENT WaitForPacket;
    EFI_SIMPLE_NETWORK_MODE *Mode;
};

#define EFI_SIMPLE_NETWORK_PROTOCOL_GUID \
    {0xA19832B9, 0xAC25, 0x11D3, {0x9A,0x2D,0x00,0x90,0x27,0x3F,0xC1,0x4D}}

// TCP4 Service Binding (creates TCP4 child handles)
typedef struct EFI_SERVICE_BINDING_PROTOCOL EFI_SERVICE_BINDING_PROTOCOL;
struct EFI_SERVICE_BINDING_PROTOCOL {
    EFI_STATUS (EFIAPI *CreateChild)(EFI_SERVICE_BINDING_PROTOCOL *This, EFI_HANDLE *ChildHandle);
    EFI_STATUS (EFIAPI *DestroyChild)(EFI_SERVICE_BINDING_PROTOCOL *This, EFI_HANDLE ChildHandle);
};

#define EFI_TCP4_SERVICE_BINDING_GUID \
    {0x00720665, 0x67EB, 0x4a99, {0xBA,0xF7,0xD3,0xC3,0x3A,0x1C,0x7C,0xC9}}

// TCP4 types
typedef struct { uint8_t Addr[4]; } EFI_IPv4_ADDRESS;

typedef struct {
    bool              UseDefaultAddress;
    EFI_IPv4_ADDRESS  StationAddress;
    EFI_IPv4_ADDRESS  SubnetMask;
    uint16_t          StationPort;
    EFI_IPv4_ADDRESS  RemoteAddress;
    uint16_t          RemotePort;
    bool              ActiveFlag;
} EFI_TCP4_ACCESS_POINT;

typedef struct {
    uint32_t ReceiveBufferSize;
    uint32_t SendBufferSize;
    uint32_t MaxSynBackLog;
    uint32_t ConnectionTimeout;
    uint32_t DataRetries;
    uint32_t FinTimeout;
    uint32_t TimeWaitTimeout;
    uint32_t KeepAliveProbes;
    uint32_t KeepAliveTime;
    uint32_t KeepAliveInterval;
    bool     EnableNagle;
    bool     EnableTimeStamp;
    bool     EnableWindowScaling;
    bool     EnableSelectiveAck;
    bool     EnablePathMtuDiscovery;
} EFI_TCP4_OPTION;

typedef struct {
    uint8_t             TypeOfService;
    uint8_t             TimeToLive;
    EFI_TCP4_ACCESS_POINT AccessPoint;
    EFI_TCP4_OPTION     *ControlOption;
} EFI_TCP4_CONFIG_DATA;

// Completion tokens
typedef struct {
    EFI_EVENT  Event;
    EFI_STATUS Status;
} EFI_TCP4_COMPLETION_TOKEN;

typedef struct {
    EFI_TCP4_COMPLETION_TOKEN CompletionToken;
    EFI_HANDLE NewChildHandle;
} EFI_TCP4_LISTEN_TOKEN;

typedef struct {
    uint32_t FragmentLength;
    void     *FragmentBuffer;
} EFI_TCP4_FRAGMENT_DATA;

typedef struct {
    bool                    UrgentFlag;
    uint32_t                DataLength;
    uint32_t                FragmentCount;
    EFI_TCP4_FRAGMENT_DATA  FragmentTable[1];
} EFI_TCP4_RECEIVE_DATA;

typedef struct {
    bool                    Push;
    bool                    Urgent;
    uint32_t                DataLength;
    uint32_t                FragmentCount;
    EFI_TCP4_FRAGMENT_DATA  FragmentTable[1];
} EFI_TCP4_TRANSMIT_DATA;

typedef struct {
    EFI_TCP4_COMPLETION_TOKEN CompletionToken;
    union {
        EFI_TCP4_RECEIVE_DATA *RxData;
        EFI_TCP4_TRANSMIT_DATA *TxData;
    } Packet;
} EFI_TCP4_IO_TOKEN;

// TCP4 Protocol
typedef struct EFI_TCP4_PROTOCOL EFI_TCP4_PROTOCOL;
struct EFI_TCP4_PROTOCOL {
    EFI_STATUS (EFIAPI *GetModeData)(EFI_TCP4_PROTOCOL *This, void *Tcp4State, void *Tcp4ConfigData, void *Ip4ModeData, void *MnpConfigData, void *SnpModeData);
    EFI_STATUS (EFIAPI *Configure)(EFI_TCP4_PROTOCOL *This, EFI_TCP4_CONFIG_DATA *TcpConfigData);
    EFI_STATUS (EFIAPI *Routes)(EFI_TCP4_PROTOCOL *This, bool DeleteRoute, EFI_IPv4_ADDRESS *SubnetAddress, EFI_IPv4_ADDRESS *SubnetMask, EFI_IPv4_ADDRESS *GatewayAddress);
    EFI_STATUS (EFIAPI *Connect)(EFI_TCP4_PROTOCOL *This, EFI_TCP4_COMPLETION_TOKEN *ConnectionToken);
    EFI_STATUS (EFIAPI *Accept)(EFI_TCP4_PROTOCOL *This, EFI_TCP4_LISTEN_TOKEN *ListenToken);
    EFI_STATUS (EFIAPI *Transmit)(EFI_TCP4_PROTOCOL *This, EFI_TCP4_IO_TOKEN *Token);
    EFI_STATUS (EFIAPI *Receive)(EFI_TCP4_PROTOCOL *This, EFI_TCP4_IO_TOKEN *Token);
    EFI_STATUS (EFIAPI *Close)(EFI_TCP4_PROTOCOL *This, EFI_TCP4_COMPLETION_TOKEN *CloseToken);
    EFI_STATUS (EFIAPI *Cancel)(EFI_TCP4_PROTOCOL *This, EFI_TCP4_COMPLETION_TOKEN *CompletionToken);
    EFI_STATUS (EFIAPI *Poll)(EFI_TCP4_PROTOCOL *This);
};

#define EFI_TCP4_PROTOCOL_GUID \
    {0x65530BC7, 0xA359, 0x410F, {0xB0,0x10,0x5A,0xAD,0xC7,0xEC,0x2B,0x62}}

// CreateEvent / BS->CreateEvent needed for TCP tokens
// Already in boot services at offset 80, but typed as void*. We need it typed.
// We'll cast in the code.

// Image Security Database GUID (for db/dbx variables)
#define EFI_IMAGE_SECURITY_DATABASE_GUID \
    {0xd719b2cb, 0x3d3a, 0x4596, {0xa3,0xbc,0xda,0xd0,0x0e,0x67,0x65,0x6f}}

// EFI_SIGNATURE_LIST / EFI_SIGNATURE_DATA for Secure Boot key parsing
typedef struct {
    EFI_GUID SignatureType;
    uint32_t SignatureListSize;
    uint32_t SignatureHeaderSize;
    uint32_t SignatureSize;
} EFI_SIGNATURE_LIST;

typedef struct {
    EFI_GUID SignatureOwner;
} EFI_SIGNATURE_DATA;

// Well-known signature type GUIDs
#define EFI_CERT_X509_GUID \
    {0xa5c059a1, 0x94e4, 0x4aa7, {0x87,0xb5,0xab,0x15,0x5c,0x2b,0xf0,0x72}}
#define EFI_CERT_SHA256_GUID \
    {0xc1c41626, 0x504c, 0x4092, {0xac,0xa9,0x41,0xf9,0x36,0x93,0x43,0x28}}
#define EFI_CERT_RSA2048_GUID \
    {0x3c5766e8, 0x269c, 0x4e34, {0xaa,0x14,0xed,0x77,0x6e,0x85,0xb3,0xb6}}

// CPUID inline helper
static inline void cpuid(uint32_t leaf, uint32_t *eax, uint32_t *ebx, uint32_t *ecx, uint32_t *edx) {
    __asm__ volatile("cpuid"
        : "=a"(*eax), "=b"(*ebx), "=c"(*ecx), "=d"(*edx)
        : "a"(leaf), "c"(0));
}

// Inline I/O port access for i8042 mouse
static inline uint8_t inb(uint16_t port) {
    uint8_t val;
    __asm__ volatile("inb %1, %0" : "=a"(val) : "Nd"(port));
    return val;
}
static inline void outb(uint16_t port, uint8_t val) {
    __asm__ volatile("outb %0, %1" : : "a"(val), "Nd"(port));
}
