#include <stdint.h>
#include <stddef.h>

typedef uint64_t EFI_STATUS;
typedef uint64_t EFI_PHYSICAL_ADDRESS;
typedef uint64_t UINTN;
typedef uint16_t CHAR16;
typedef void *EFI_HANDLE;

#define EFI_SUCCESS             0x0000000000000000ULL
#define EFI_INVALID_PARAMETER   0x8000000000000002ULL
#define EFI_BUFFER_TOO_SMALL    0x8000000000000005ULL
#define EFI_OUT_OF_RESOURCES    0x8000000000000009ULL
#define EFI_NOT_FOUND           0x800000000000000EULL

#define EFI_ALLOCATE_ANY_PAGES  0
#define EFI_ALLOCATE_MAX_ADDRESS 1

#define EFI_LOADER_CODE         1
#define EFI_LOADER_DATA         2

/* Keep boot information and modules in the kernel's initial identity map. */
#define BOOT_MAX_ADDRESS        (128u * 1024u * 1024u - 1u)
#define BOOT_MIN_ADDRESS        (12u * 1024u * 1024u)

#define EFI_FILE_MODE_READ      0x0000000000000001ULL

#define EFIAPI __attribute__((ms_abi))

typedef struct {
    uint32_t Data1;
    uint16_t Data2;
    uint16_t Data3;
    uint8_t  Data4[8];
} EFI_GUID;

typedef struct {
    EFI_GUID VendorGuid;
    void *VendorTable;
} EFI_CONFIGURATION_TABLE;

typedef struct {
    uint64_t Signature;
    uint32_t Revision;
    uint32_t HeaderSize;
    uint32_t CRC32;
    uint32_t Reserved;
} EFI_TABLE_HEADER;

typedef struct _EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL;
typedef struct _EFI_BOOT_SERVICES EFI_BOOT_SERVICES;
typedef struct _EFI_SYSTEM_TABLE EFI_SYSTEM_TABLE;
typedef struct _EFI_FILE_PROTOCOL EFI_FILE_PROTOCOL;
typedef struct _EFI_SIMPLE_FILE_SYSTEM_PROTOCOL EFI_SIMPLE_FILE_SYSTEM_PROTOCOL;
typedef struct _EFI_LOADED_IMAGE_PROTOCOL EFI_LOADED_IMAGE_PROTOCOL;
typedef struct _EFI_GRAPHICS_OUTPUT_PROTOCOL EFI_GRAPHICS_OUTPUT_PROTOCOL;

typedef EFI_STATUS (EFIAPI *EFI_OUTPUT_STRING)(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This, CHAR16 *String);
typedef EFI_STATUS (EFIAPI *EFI_OPEN_VOLUME)(EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *This, EFI_FILE_PROTOCOL **Root);
typedef EFI_STATUS (EFIAPI *EFI_FILE_OPEN)(EFI_FILE_PROTOCOL *This, EFI_FILE_PROTOCOL **NewHandle, CHAR16 *FileName, uint64_t OpenMode, uint64_t Attributes);
typedef EFI_STATUS (EFIAPI *EFI_FILE_CLOSE)(EFI_FILE_PROTOCOL *This);
typedef EFI_STATUS (EFIAPI *EFI_FILE_READ)(EFI_FILE_PROTOCOL *This, UINTN *BufferSize, void *Buffer);
typedef EFI_STATUS (EFIAPI *EFI_FILE_GET_INFO)(EFI_FILE_PROTOCOL *This, EFI_GUID *InformationType, UINTN *BufferSize, void *Buffer);
typedef EFI_STATUS (EFIAPI *EFI_HANDLE_PROTOCOL)(EFI_HANDLE Handle, EFI_GUID *Protocol, void **Interface);
typedef EFI_STATUS (EFIAPI *EFI_ALLOCATE_PAGES)(int Type, int MemoryType, UINTN Pages, EFI_PHYSICAL_ADDRESS *Memory);
typedef EFI_STATUS (EFIAPI *EFI_FREE_PAGES)(EFI_PHYSICAL_ADDRESS Memory, UINTN Pages);
typedef EFI_STATUS (EFIAPI *EFI_ALLOCATE_POOL)(int MemoryType, UINTN Size, void **Buffer);
typedef EFI_STATUS (EFIAPI *EFI_FREE_POOL)(void *Buffer);
typedef EFI_STATUS (EFIAPI *EFI_GET_MEMORY_MAP)(UINTN *MemoryMapSize, void *MemoryMap, UINTN *MapKey, UINTN *DescriptorSize, uint32_t *DescriptorVersion);
typedef EFI_STATUS (EFIAPI *EFI_EXIT_BOOT_SERVICES)(EFI_HANDLE ImageHandle, UINTN MapKey);
typedef EFI_STATUS (EFIAPI *EFI_LOCATE_PROTOCOL)(EFI_GUID *Protocol, void *Registration, void **Interface);
typedef EFI_STATUS (EFIAPI *EFI_SET_WATCHDOG_TIMER)(UINTN Timeout, uint64_t WatchdogCode, UINTN DataSize, CHAR16 *WatchdogData);

typedef struct _EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL {
    void *Reset;
    EFI_OUTPUT_STRING OutputString;
    void *TestString;
    void *QueryMode;
    void *SetMode;
    void *SetAttribute;
    void *ClearScreen;
    void *SetCursorPosition;
    void *EnableCursor;
    void *Mode;
} EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL;

typedef struct _EFI_LOADED_IMAGE_PROTOCOL {
    uint32_t Revision;
    EFI_HANDLE ParentHandle;
    EFI_SYSTEM_TABLE *SystemTable;
    EFI_HANDLE DeviceHandle;
    void *FilePath;
    void *Reserved;
    uint32_t LoadOptionsSize;
    void *LoadOptions;
    void *ImageBase;
    uint64_t ImageSize;
    uint32_t ImageCodeType;
    uint32_t ImageDataType;
    void *Unload;
} EFI_LOADED_IMAGE_PROTOCOL;

typedef struct _EFI_SIMPLE_FILE_SYSTEM_PROTOCOL {
    uint64_t Revision;
    EFI_OPEN_VOLUME OpenVolume;
} EFI_SIMPLE_FILE_SYSTEM_PROTOCOL;

struct _EFI_FILE_PROTOCOL {
    uint64_t Revision;
    EFI_FILE_OPEN Open;
    EFI_FILE_CLOSE Close;
    void *Delete;
    EFI_FILE_READ Read;
    void *Write;
    void *GetPosition;
    void *SetPosition;
    EFI_FILE_GET_INFO GetInfo;
    void *SetInfo;
    void *Flush;
};

typedef struct {
    uint32_t Version;
    uint32_t HorizontalResolution;
    uint32_t VerticalResolution;
    uint32_t PixelFormat;
    struct {
        uint32_t RedMask;
        uint32_t GreenMask;
        uint32_t BlueMask;
        uint32_t ReservedMask;
    } PixelInformation;
    uint32_t PixelsPerScanLine;
} EFI_GRAPHICS_OUTPUT_MODE_INFORMATION;

typedef struct {
    uint32_t MaxMode;
    uint32_t Mode;
    EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *Info;
    UINTN SizeOfInfo;
    EFI_PHYSICAL_ADDRESS FrameBufferBase;
    UINTN FrameBufferSize;
} EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE;

typedef struct _EFI_GRAPHICS_OUTPUT_PROTOCOL {
    void *QueryMode;
    void *SetMode;
    void *Blt;
    EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE *Mode;
} EFI_GRAPHICS_OUTPUT_PROTOCOL;

struct _EFI_SYSTEM_TABLE {
    EFI_TABLE_HEADER Hdr;
    CHAR16 *FirmwareVendor;
    uint32_t FirmwareRevision;
    EFI_HANDLE ConsoleInHandle;
    void *ConIn;
    EFI_HANDLE ConsoleOutHandle;
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *ConOut;
    EFI_HANDLE StandardErrorHandle;
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *StdErr;
    void *RuntimeServices;
    EFI_BOOT_SERVICES *BootServices;
    UINTN NumberOfTableEntries;
    void *ConfigurationTable;
};

struct _EFI_BOOT_SERVICES {
    EFI_TABLE_HEADER Hdr;
    void *RaiseTPL;
    void *RestoreTPL;
    EFI_ALLOCATE_PAGES AllocatePages;
    EFI_FREE_PAGES FreePages;
    EFI_GET_MEMORY_MAP GetMemoryMap;
    EFI_ALLOCATE_POOL AllocatePool;
    EFI_FREE_POOL FreePool;
    void *CreateEvent;
    void *SetTimer;
    void *WaitForEvent;
    void *SignalEvent;
    void *CloseEvent;
    void *CheckEvent;
    void *InstallProtocolInterface;
    void *ReinstallProtocolInterface;
    void *UninstallProtocolInterface;
    EFI_HANDLE_PROTOCOL HandleProtocol;
    void *Reserved;
    void *RegisterProtocolNotify;
    void *LocateHandle;
    void *LocateDevicePath;
    void *InstallConfigurationTable;
    void *LoadImage;
    void *StartImage;
    void *Exit;
    void *UnloadImage;
    EFI_EXIT_BOOT_SERVICES ExitBootServices;
    void *GetNextMonotonicCount;
    void *Stall;
    EFI_SET_WATCHDOG_TIMER SetWatchdogTimer;
    void *ConnectController;
    void *DisconnectController;
    void *OpenProtocol;
    void *CloseProtocol;
    void *OpenProtocolInformation;
    void *ProtocolsPerHandle;
    void *LocateHandleBuffer;
    EFI_LOCATE_PROTOCOL LocateProtocol;
    void *InstallMultipleProtocolInterfaces;
    void *UninstallMultipleProtocolInterfaces;
    void *CalculateCrc32;
    void *CopyMem;
    void *SetMem;
    void *CreateEventEx;
};

typedef struct {
    uint64_t Size;
    uint64_t FileSize;
    uint64_t PhysicalSize;
} EFI_FILE_INFO;

typedef struct {
    uint32_t mb_flags;
    uint32_t mem_lower;
    uint32_t mem_upper;
    uint32_t boot_device;
    uint32_t cmdline;
    uint32_t mods_count;
    uint32_t mods_addr;
    uint32_t syms[4];
    uint32_t mmap_length;
    uint32_t mmap_addr;
    uint32_t drives_length;
    uint32_t drives_addr;
    uint32_t config_table;
    uint32_t boot_loader_name;
    uint32_t apm_table;
    uint32_t vbe_control_info;
    uint32_t vbe_mode_info;
    uint16_t vbe_mode;
    uint16_t vbe_interface_seg;
    uint16_t vbe_interface_off;
    uint16_t vbe_interface_len;
    uint64_t framebuffer_addr;
    uint32_t framebuffer_pitch;
    uint32_t framebuffer_width;
    uint32_t framebuffer_height;
    uint8_t  framebuffer_bpp;
    uint8_t  framebuffer_type;
    uint8_t  color_info[6];
    /* Private MB1 extension, present only with flag 31. */
    uint8_t  acpi_rsdp[36];
    uint32_t ap_start_page; /* flag 30, EFI-reserved SIPI page */
} multiboot_info_t;

typedef struct {
    uint32_t mod_start;
    uint32_t mod_end;
    uint32_t string;
    uint32_t reserved;
} multiboot_module_t;

_Static_assert(offsetof(multiboot_info_t, color_info) == 110,
               "Multiboot framebuffer RGB fields must retain their ABI offsets");
_Static_assert(offsetof(multiboot_info_t, acpi_rsdp) == 116, "RSDP handoff offset");
_Static_assert(sizeof(multiboot_module_t) == 16, "Multiboot module ABI");

typedef struct {
    void *snapshot;
    void *multiboot;
    UINTN capacity;
} boot_memory_maps_t;

typedef struct {
    uint8_t e_ident[16];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint32_t e_entry;
    uint32_t e_phoff;
    uint32_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
} elf32_ehdr_t;

typedef struct {
    uint32_t p_type;
    uint32_t p_offset;
    uint32_t p_vaddr;
    uint32_t p_paddr;
    uint32_t p_filesz;
    uint32_t p_memsz;
    uint32_t p_flags;
    uint32_t p_align;
} elf32_phdr_t;

typedef struct {
    uint8_t e_ident[16];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint64_t e_entry;
    uint64_t e_phoff;
    uint64_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
} elf64_ehdr_t;

typedef struct {
    uint32_t p_type;
    uint32_t p_flags;
    uint64_t p_offset;
    uint64_t p_vaddr;
    uint64_t p_paddr;
    uint64_t p_filesz;
    uint64_t p_memsz;
    uint64_t p_align;
} elf64_phdr_t;

#define ELF32_MAGIC 0x464C457FU
#define ELF32_CLASS_32 1
#define ELF32_DATA_LSB 1
#define ELF32_VERSION_CURRENT 1
#define ELF32_PT_LOAD 1

#define EFI_ERROR_MASK 0x8000000000000000ULL
#define EFI_ERROR(x) (((x) & EFI_ERROR_MASK) != 0)

static const EFI_GUID gEfiLoadedImageProtocolGuid =
    { 0x5B1B31A1, 0x9562, 0x11D2, { 0x8E, 0x3F, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B } };
static const EFI_GUID gEfiSimpleFileSystemProtocolGuid =
    { 0x964E5B22, 0x6459, 0x11D2, { 0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B } };
static const EFI_GUID gEfiFileInfoGuid =
    { 0x09576E92, 0x6D3F, 0x11D2, { 0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B } };
static const EFI_GUID gEfiGraphicsOutputProtocolGuid =
    { 0x9042A9DE, 0x23DC, 0x4A38, { 0x96, 0xFB, 0x7A, 0xDE, 0xD0, 0x80, 0x51, 0x6A } };
static const EFI_GUID gEfiAcpi20TableGuid =
    { 0x8868E871, 0xE4F1, 0x11D3, { 0xBC, 0x22, 0x00, 0x80, 0xC7, 0x3C, 0x88, 0x81 } };
static const EFI_GUID gEfiAcpiTableGuid =
    { 0xEB9D2D30, 0x2D88, 0x11D3, { 0x9A, 0x16, 0x00, 0x90, 0x27, 0x3F, 0xC1, 0x4D } };

extern void enter_kernel_compat(uint32_t entry, uint32_t mb_magic, uint32_t mb_info, uint32_t stack_top);
extern void enter_kernel_long(uint64_t entry, uint32_t mb_magic, uint32_t mb_info, uint32_t stack_top);
extern const uint8_t compat_trampoline_start[], compat_trampoline_end[];

typedef void (EFIAPI *compat_entry_t)(uint32_t, uint32_t, uint32_t, uint32_t);

static void copy_bytes(void *dst, const void *src, UINTN len) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (len--) {
        *d++ = *s++;
    }
}

static void fill_bytes(void *dst, uint8_t value, UINTN len) {
    uint8_t *d = (uint8_t *)dst;
    while (len--) {
        *d++ = value;
    }
}

static int guid_equal(const EFI_GUID *left, const EFI_GUID *right) {
    if (left->Data1 != right->Data1 || left->Data2 != right->Data2 ||
        left->Data3 != right->Data3) return 0;
    for (UINTN i = 0; i < sizeof(left->Data4); i++)
        if (left->Data4[i] != right->Data4[i]) return 0;
    return 1;
}

static void populate_acpi_rsdp(EFI_SYSTEM_TABLE *st, multiboot_info_t *mb) {
    const EFI_GUID *guids[] = { &gEfiAcpi20TableGuid, &gEfiAcpiTableGuid };
    const EFI_CONFIGURATION_TABLE *tables =
        (const EFI_CONFIGURATION_TABLE *)st->ConfigurationTable;
    if (!tables || st->NumberOfTableEntries > 4096) return;

    for (UINTN g = 0; g < sizeof(guids) / sizeof(guids[0]); g++) {
        for (UINTN i = 0; i < st->NumberOfTableEntries; i++) {
            if (!guid_equal(&tables[i].VendorGuid, guids[g]) ||
                !tables[i].VendorTable) continue;
            /* The RSDP itself may be above 4 GiB. Copy it while still in
             * long mode. MB1 config_table is reserved for BIOS ROM data. */
            const uint8_t *rsdp = tables[i].VendorTable;
            uint8_t sum = 0;
            int signature_ok = 1;
            for (uint32_t j = 0; j < 20; j++) {
                if (j < 8 && rsdp[j] != "RSD PTR "[j]) signature_ok = 0;
                sum += rsdp[j];
            }
            if (!signature_ok || sum || rsdp[15] == 1) continue;
            uint32_t size = 20;
            if (rsdp[15] >= 2) {
                copy_bytes(&size, rsdp + 20, sizeof(size));
                if (size != sizeof(mb->acpi_rsdp)) continue;
            }
            for (uint32_t j = 20; j < size; j++) sum += rsdp[j];
            if (sum) continue;
            copy_bytes(mb->acpi_rsdp, rsdp, size);
            mb->mb_flags |= 1u << 31;
            return;
        }
    }
}

static void console_puts(EFI_SYSTEM_TABLE *st, const CHAR16 *msg) {
    if (st == NULL || st->ConOut == NULL || st->ConOut->OutputString == NULL) {
        return;
    }
    st->ConOut->OutputString(st->ConOut, (CHAR16 *)msg);
}

static void panic(EFI_SYSTEM_TABLE *st, const CHAR16 *msg) {
    console_puts(st, msg);
    __asm__ volatile ("cli");
    for (;;) {
        __asm__ volatile ("hlt");
    }
}

static EFI_STATUS allocate_boot_pages(EFI_BOOT_SERVICES *bs, int memory_type,
                                       UINTN pages, EFI_PHYSICAL_ADDRESS *address) {
    if (!pages || pages > (BOOT_MAX_ADDRESS + 1ULL - BOOT_MIN_ADDRESS) / 0x1000u)
        return EFI_OUT_OF_RESOURCES;
    *address = BOOT_MAX_ADDRESS;
    EFI_STATUS status = bs->AllocatePages(EFI_ALLOCATE_MAX_ADDRESS,
        memory_type, pages, address);
    if (EFI_ERROR(status)) return status;
    /* The user program/stack replace mappings in 8..12 MiB. Never place
     * persistent loader data there, even on fragmented firmware maps. */
    if (*address < BOOT_MIN_ADDRESS ||
        *address > BOOT_MAX_ADDRESS + 1ULL - pages * 0x1000u) {
        bs->FreePages(*address, pages);
        return EFI_OUT_OF_RESOURCES;
    }
    return EFI_SUCCESS;
}

static EFI_STATUS read_entire_file_at(EFI_BOOT_SERVICES *bs, EFI_FILE_PROTOCOL *file,
                                      void **data_out, UINTN *size_out,
                                      EFI_PHYSICAL_ADDRESS max_address) {
    EFI_STATUS status;
    UINTN info_size = 0;

    status = file->GetInfo(file, (EFI_GUID *)&gEfiFileInfoGuid, &info_size, NULL);
    if (status != EFI_BUFFER_TOO_SMALL || info_size < sizeof(EFI_FILE_INFO)) {
        return EFI_ERROR(status) ? status : EFI_INVALID_PARAMETER;
    }

    void *info_buf = NULL;
    status = ((EFI_ALLOCATE_POOL)bs->AllocatePool)(EFI_LOADER_DATA, info_size, &info_buf);
    if (EFI_ERROR(status)) {
        return status;
    }

    status = file->GetInfo(file, (EFI_GUID *)&gEfiFileInfoGuid, &info_size, info_buf);
    if (EFI_ERROR(status)) {
        ((EFI_FREE_POOL)bs->FreePool)(info_buf);
        return status;
    }

    EFI_FILE_INFO *info = (EFI_FILE_INFO *)info_buf;
    UINTN file_size = (UINTN)info->FileSize;
    ((EFI_FREE_POOL)bs->FreePool)(info_buf);
    if (file_size > (UINTN)-1 - 0xFFFu) return EFI_INVALID_PARAMETER;

    UINTN pages = (file_size + 0xFFFu) / 0x1000u;
    if (pages == 0) {
        pages = 1;
    }

    EFI_PHYSICAL_ADDRESS addr = max_address;
    if (max_address == BOOT_MAX_ADDRESS) {
        status = allocate_boot_pages(bs, EFI_LOADER_DATA, pages, &addr);
    } else {
        status = bs->AllocatePages(max_address ? EFI_ALLOCATE_MAX_ADDRESS :
            EFI_ALLOCATE_ANY_PAGES, EFI_LOADER_DATA, pages, &addr);
    }
    if (EFI_ERROR(status)) {
        return status;
    }

    void *buffer = (void *)(uintptr_t)addr;
    UINTN read_size = file_size;
    status = file->Read(file, &read_size, buffer);
    if (EFI_ERROR(status) || read_size != file_size) {
        bs->FreePages(addr, pages);
        return EFI_ERROR(status) ? status : EFI_BUFFER_TOO_SMALL;
    }

    *data_out = buffer;
    *size_out = file_size;
    return EFI_SUCCESS;
}

static EFI_STATUS read_entire_file(EFI_BOOT_SERVICES *bs, EFI_FILE_PROTOCOL *file,
                                    void **data_out, UINTN *size_out) {
    return read_entire_file_at(bs, file, data_out, size_out, 0);
}

static EFI_STATUS load_rootfs_module(EFI_BOOT_SERVICES *bs, EFI_HANDLE image_handle,
                                      multiboot_info_t *mb) {
    EFI_LOADED_IMAGE_PROTOCOL *loaded = NULL;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs = NULL;
    EFI_FILE_PROTOCOL *root = NULL, *file = NULL;
    EFI_STATUS status = bs->HandleProtocol(image_handle,
        (EFI_GUID *)&gEfiLoadedImageProtocolGuid, (void **)&loaded);
    if (EFI_ERROR(status) || !loaded) return EFI_INVALID_PARAMETER;
    status = bs->HandleProtocol(loaded->DeviceHandle,
        (EFI_GUID *)&gEfiSimpleFileSystemProtocolGuid, (void **)&fs);
    if (EFI_ERROR(status) || !fs) return EFI_INVALID_PARAMETER;
    status = fs->OpenVolume(fs, &root);
    if (EFI_ERROR(status)) return status;
    status = root->Open(root, &file, L"\\boot\\rootfs.img", EFI_FILE_MODE_READ, 0);
    root->Close(root);
    if (EFI_ERROR(status)) return status;

    void *image = NULL;
    UINTN size = 0;
    status = read_entire_file_at(bs, file, &image, &size, BOOT_MAX_ADDRESS);
    file->Close(file);
    if (EFI_ERROR(status)) return status;
    if ((uintptr_t)image < BOOT_MIN_ADDRESS || size == 0 ||
        size > BOOT_MAX_ADDRESS + 1ULL - (uintptr_t)image) {
        bs->FreePages((uintptr_t)image, size ? (size + 0xFFFu) / 0x1000u : 1);
        return EFI_INVALID_PARAMETER;
    }

    multiboot_module_t *module = (void *)((uint8_t *)mb + 0x200);
    char *name = (void *)((uint8_t *)mb + 0x300);
    copy_bytes(name, "rootfs", 7);
    module->mod_start = (uint32_t)(uintptr_t)image;
    module->mod_end = module->mod_start + (uint32_t)size;
    module->string = (uint32_t)(uintptr_t)name;
    module->reserved = 0;
    mb->mods_addr = (uint32_t)(uintptr_t)module;
    mb->mods_count = 1;
    mb->mb_flags |= 1u << 3;
    return EFI_SUCCESS;
}

static EFI_STATUS load_cmdline_from_file(EFI_BOOT_SERVICES *bs, EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs, char *cmdline_buf, UINTN buf_size) {
    EFI_FILE_PROTOCOL *root = NULL;
    EFI_STATUS status = fs->OpenVolume(fs, &root);
    if (EFI_ERROR(status) || root == NULL) {
        return status;
    }

    EFI_FILE_PROTOCOL *file = NULL;
    status = root->Open(root, &file, L"\\cmdline.txt", EFI_FILE_MODE_READ, 0);
    root->Close(root);
    if (EFI_ERROR(status)) {
        return status;
    }

    UINTN file_size = 0;
    void *data = NULL;
    status = read_entire_file(bs, file, &data, &file_size);
    file->Close(file);
    if (EFI_ERROR(status)) {
        return status;
    }

    UINTN copy_len = file_size;
    if (copy_len >= buf_size) {
        copy_len = buf_size - 1;
    }
    for (UINTN i = 0; i < copy_len; i++) {
        cmdline_buf[i] = ((char *)data)[i];
    }
    cmdline_buf[copy_len] = '\0';

    bs->FreePages((EFI_PHYSICAL_ADDRESS)(uintptr_t)data,
                  file_size ? (file_size + 0xFFFu) / 0x1000u : 1);
    return EFI_SUCCESS;
}

static EFI_STATUS load_kernel_image(EFI_BOOT_SERVICES *bs, EFI_SYSTEM_TABLE *st, EFI_HANDLE image_handle, void **image_out, UINTN *size_out) {
    EFI_STATUS status;
    EFI_LOADED_IMAGE_PROTOCOL *loaded_image = NULL;
    status = ((EFI_HANDLE_PROTOCOL)bs->HandleProtocol)(image_handle, (EFI_GUID *)&gEfiLoadedImageProtocolGuid, (void **)&loaded_image);
    if (EFI_ERROR(status)) {
        console_puts(st, L"HandleProtocol(LoadedImage) failed\r\n");
        return status;
    }

    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs = NULL;
    status = ((EFI_HANDLE_PROTOCOL)bs->HandleProtocol)(loaded_image->DeviceHandle, (EFI_GUID *)&gEfiSimpleFileSystemProtocolGuid, (void **)&fs);
    if (EFI_ERROR(status)) {
        console_puts(st, L"HandleProtocol(SimpleFileSystem) failed\r\n");
        return status;
    }

    EFI_FILE_PROTOCOL *root = NULL;
    status = fs->OpenVolume(fs, &root);
    if (EFI_ERROR(status)) {
        console_puts(st, L"OpenVolume failed\r\n");
        return status;
    }

    EFI_FILE_PROTOCOL *file = NULL;
    status = root->Open(root, &file, L"\\boot\\kernel.bin", EFI_FILE_MODE_READ, 0);
    root->Close(root);
    if (EFI_ERROR(status)) {
        console_puts(st, L"Open(\\boot\\kernel.bin) failed\r\n");
        return status;
    }

    void *image = NULL;
    UINTN size = 0;
    status = read_entire_file(bs, file, &image, &size);
    file->Close(file);
    if (EFI_ERROR(status)) {
        console_puts(st, L"Read kernel file failed\r\n");
        return status;
    }

    *image_out = image;
    *size_out = size;
    return EFI_SUCCESS;
}

static EFI_STATUS load_kernel_elf(EFI_SYSTEM_TABLE *st, void *image, UINTN image_size,
                                  uint64_t *entry_out, int *is_64bit_out) {
    const EFI_STATUS invalid = 0x8000000000000001ULL;
    if (image_size < sizeof(elf32_ehdr_t)) return invalid;
    uint8_t *ident = image;
    if (*(uint32_t *)ident != ELF32_MAGIC || ident[5] != 1 || ident[6] != 1)
        return invalid;
    uint64_t entry, table_offset;
    uint16_t count, stride;
    int wide = ident[4] == 2;
    if (wide) {
        if (image_size < sizeof(elf64_ehdr_t)) return invalid;
        elf64_ehdr_t *header = image;
        if (header->e_type != 2 || header->e_machine != 62 || header->e_version != 1 ||
            header->e_phentsize != sizeof(elf64_phdr_t)) return invalid;
        entry = header->e_entry;
        table_offset = header->e_phoff;
        count = header->e_phnum;
        stride = header->e_phentsize;
    } else {
        elf32_ehdr_t *header = image;
        if (ident[4] != 1 || header->e_type != 2 || header->e_machine != 3 ||
            header->e_version != 1 || header->e_phentsize != sizeof(elf32_phdr_t))
            return invalid;
        entry = header->e_entry;
        table_offset = header->e_phoff;
        count = header->e_phnum;
        stride = header->e_phentsize;
    }
    if (table_offset > image_size || (UINTN)count * stride > image_size - table_offset)
        return invalid;
    uint64_t first = 0x100000000ULL, last = 0;
    int entry_valid = 0;
    for (unsigned pass = 0; pass < 2; pass++) {
        for (uint16_t index = 0; index < count; index++) {
            void *record = (uint8_t *)image + table_offset + (UINTN)index * stride;
            uint64_t target, virtual_address, offset, filesz, memsz;
            uint32_t type, flags;
            if (wide) {
                elf64_phdr_t *segment = record;
                type = segment->p_type;
                flags = segment->p_flags;
                target = segment->p_paddr ? segment->p_paddr : segment->p_vaddr;
                virtual_address = segment->p_vaddr;
                offset = segment->p_offset;
                filesz = segment->p_filesz;
                memsz = segment->p_memsz;
            } else {
                elf32_phdr_t *segment = record;
                type = segment->p_type;
                flags = segment->p_flags;
                target = segment->p_paddr ? segment->p_paddr : segment->p_vaddr;
                virtual_address = segment->p_vaddr;
                offset = segment->p_offset;
                filesz = segment->p_filesz;
                memsz = segment->p_memsz;
            }
            if (type != 1) continue;
            if (offset > image_size || filesz > image_size - offset || memsz < filesz ||
                target < 0x100000ULL || target >= 0x100000000ULL ||
                memsz > 0x100000000ULL - target || virtual_address != target)
                return invalid;
            if (!memsz) continue;
            if (pass == 0) {
                if (target < first) first = target;
                if (target + memsz > last) last = target + memsz;
                if ((flags & 1) && entry >= target && entry - target < filesz)
                    entry_valid = 1;
            } else {
                copy_bytes((void *)(uintptr_t)target, (uint8_t *)image + offset, filesz);
                fill_bytes((void *)(uintptr_t)(target + filesz), 0, memsz - filesz);
            }
        }
        if (pass == 0) {
            if (!entry_valid || last <= first) return invalid;
            EFI_PHYSICAL_ADDRESS base = first & ~0xFFFULL;
            EFI_STATUS status = st->BootServices->AllocatePages(2, EFI_LOADER_CODE,
                (last - base + 0xFFF) / 0x1000, &base);
            if (EFI_ERROR(status)) return status;
        }
    }
    *entry_out = entry;
    *is_64bit_out = wide;
    return EFI_SUCCESS;
}

static EFI_STATUS prepare_multiboot_info(EFI_BOOT_SERVICES *bs, EFI_SYSTEM_TABLE *st, multiboot_info_t **mb_out, uint32_t *mb_phys_out, char **cmdline_out) {
    EFI_STATUS status;
    EFI_PHYSICAL_ADDRESS addr = BOOT_MAX_ADDRESS;
    status = allocate_boot_pages(bs, EFI_LOADER_DATA, 2, &addr);
    if (EFI_ERROR(status)) {
        console_puts(st, L"AllocatePages for mb info failed\r\n");
        return status;
    }

    multiboot_info_t *mb = (multiboot_info_t *)(uintptr_t)addr;
    fill_bytes(mb, 0, 0x2000);
    *mb_out = mb;
    *mb_phys_out = (uint32_t)addr;
    *cmdline_out = (char *)(uintptr_t)(addr + 0x1000);
    return EFI_SUCCESS;
}

static EFI_STATUS prepare_low_stack(EFI_BOOT_SERVICES *bs, uint32_t *stack_top_out) {
    EFI_STATUS status;
    EFI_PHYSICAL_ADDRESS addr = BOOT_MAX_ADDRESS;
    status = allocate_boot_pages(bs, EFI_LOADER_DATA, 4, &addr);
    if (EFI_ERROR(status)) {
        return status;
    }
    *stack_top_out = (uint32_t)(addr + 4u * 0x1000u);
    return EFI_SUCCESS;
}

static EFI_STATUS prepare_compat_trampoline(EFI_BOOT_SERVICES *bs,
                                            compat_entry_t *entry_out) {
    UINTN size = (UINTN)(compat_trampoline_end - compat_trampoline_start);
    UINTN pages = (size + 0xFFFu) / 0x1000u;
    EFI_PHYSICAL_ADDRESS address = BOOT_MAX_ADDRESS;
    EFI_STATUS status = allocate_boot_pages(bs, EFI_LOADER_CODE, pages, &address);
    if (EFI_ERROR(status)) return status;
    copy_bytes((void *)(uintptr_t)address, compat_trampoline_start, size);
    *entry_out = (compat_entry_t)(uintptr_t)address;
    return EFI_SUCCESS;
}

static void populate_framebuffer_info(EFI_BOOT_SERVICES *bs, EFI_SYSTEM_TABLE *st, multiboot_info_t *mb) {
    EFI_GRAPHICS_OUTPUT_PROTOCOL *gop = NULL;
    EFI_STATUS status = ((EFI_LOCATE_PROTOCOL)bs->LocateProtocol)((EFI_GUID *)&gEfiGraphicsOutputProtocolGuid, NULL, (void **)&gop);
    if (EFI_ERROR(status) || gop == NULL || gop->Mode == NULL || gop->Mode->Info == NULL) {
        console_puts(st, L"GOP unavailable; falling back to text mode\r\n");
        return;
    }
    if (gop->Mode->Info->PixelFormat > 1 || !gop->Mode->FrameBufferBase) {
        console_puts(st, L"GOP pixel format unsupported\r\n");
        return;
    }
    uint64_t pitch = (uint64_t)gop->Mode->Info->PixelsPerScanLine * 4u;
    if (!gop->Mode->Info->HorizontalResolution ||
        !gop->Mode->Info->VerticalResolution || pitch > 0xFFFFFFFFu ||
        gop->Mode->Info->PixelsPerScanLine < gop->Mode->Info->HorizontalResolution ||
        pitch * gop->Mode->Info->VerticalResolution > gop->Mode->FrameBufferSize) {
        console_puts(st, L"GOP framebuffer dimensions invalid\r\n");
        return;
    }

    mb->framebuffer_addr = gop->Mode->FrameBufferBase;
    mb->framebuffer_pitch = gop->Mode->Info->PixelsPerScanLine * 4u;
    mb->framebuffer_width = gop->Mode->Info->HorizontalResolution;
    mb->framebuffer_height = gop->Mode->Info->VerticalResolution;
    mb->framebuffer_bpp = 32;
    mb->framebuffer_type = 1;
    mb->color_info[0] = gop->Mode->Info->PixelFormat == 0 ? 0 : 16;
    mb->color_info[1] = 8;
    mb->color_info[2] = 8;
    mb->color_info[3] = 8;
    mb->color_info[4] = gop->Mode->Info->PixelFormat == 0 ? 16 : 0;
    mb->color_info[5] = 8;
    mb->mb_flags |= (1u << 12);
}

/* Preserve reserved EFI ranges as well as usable RAM. Loader allocations
 * (kernel, modules, maps and trampoline) remain reserved after the handoff. */
#define EFI_MEMORY_CONVENTIONAL 7
#define MB_MMAP_ENTRY_SIZE 24

static UINTN convert_efi_mmap_to_multiboot(void *efi_map, UINTN efi_map_size,
                                           UINTN desc_size, uint8_t *out_buf,
                                           UINTN out_buf_size) {
    if (desc_size < 40 || !efi_map_size || efi_map_size % desc_size) return 0;
    UINTN used = 0;
    for (UINTN offset = 0; offset < efi_map_size; offset += desc_size) {
        uint8_t *entry = (uint8_t *)efi_map + offset;
        uint32_t type;
        uint64_t start, pages;
        copy_bytes(&type, entry, 4);
        copy_bytes(&start, entry + 8, 8);
        copy_bytes(&pages, entry + 24, 8);
        if (!pages) continue;
        if (pages > (~start >> 12)) return 0;
        uint64_t length = pages << 12;
        if (used + MB_MMAP_ENTRY_SIZE > out_buf_size) return 0;
        uint32_t fields[6] = {
            MB_MMAP_ENTRY_SIZE - 4, (uint32_t)start, (uint32_t)(start >> 32),
            (uint32_t)length, (uint32_t)(length >> 32), 2
        };
        if (type == EFI_MEMORY_CONVENTIONAL) fields[5] = 1;
        else if (type == 9) fields[5] = 3;  /* ACPI reclaimable */
        else if (type == 10) fields[5] = 4; /* ACPI NVS */
        else if (type == 8) fields[5] = 5;  /* unusable */
        copy_bytes(out_buf + used, fields, sizeof(fields));
        used += MB_MMAP_ENTRY_SIZE;
    }
    return used;
}

static EFI_STATUS resize_memory_map_buffers(EFI_BOOT_SERVICES *bs,
                                            boot_memory_maps_t *maps,
                                            UINTN required) {
    if (required > (UINTN)-1 - 0x2FFFu) return EFI_INVALID_PARAMETER;
    /* Allocating the buffers can split descriptors; leave ample retry space. */
    UINTN capacity = (required + 0x2FFFu) & ~0xFFFULL;
    if (capacity > (BOOT_MAX_ADDRESS + 1ULL) / 2) return EFI_INVALID_PARAMETER;
    EFI_PHYSICAL_ADDRESS address = BOOT_MAX_ADDRESS;
    EFI_STATUS status = allocate_boot_pages(bs, EFI_LOADER_DATA,
        capacity * 2 / 0x1000u, &address);
    if (EFI_ERROR(status)) return status;
    if (maps->snapshot) {
        bs->FreePages((uintptr_t)maps->snapshot, maps->capacity * 2 / 0x1000u);
    }
    maps->snapshot = (void *)(uintptr_t)address;
    maps->multiboot = (void *)(uintptr_t)(address + capacity);
    maps->capacity = capacity;
    return EFI_SUCCESS;
}

static void exit_boot_services_or_die(EFI_SYSTEM_TABLE *st, EFI_HANDLE image_handle,
                                      multiboot_info_t *mb) {
    EFI_BOOT_SERVICES *bs = st->BootServices;
    boot_memory_maps_t maps = {0};
    int exit_attempted = 0;
    for (int attempt = 0; attempt < 8; attempt++) {
        UINTN map_size = maps.capacity, map_key = 0, desc_size = 0;
        uint32_t desc_ver = 0;
        EFI_STATUS status = bs->GetMemoryMap(&map_size, maps.snapshot, &map_key,
                                             &desc_size, &desc_ver);
        if (status == EFI_BUFFER_TOO_SMALL) {
            status = resize_memory_map_buffers(bs, &maps, map_size);
            if (!EFI_ERROR(status)) continue;
        }
        if (EFI_ERROR(status))
            panic(exit_attempted ? NULL : st, L"GetMemoryMap allocation failed\r\n");
        UINTN size = convert_efi_mmap_to_multiboot(maps.snapshot, map_size,
            desc_size, maps.multiboot, maps.capacity);
        if (!size)
            panic(exit_attempted ? NULL : st, L"Memory map conversion failed\r\n");
        mb->mmap_addr = (uint32_t)(uintptr_t)maps.multiboot;
        mb->mmap_length = (uint32_t)size;
        mb->mb_flags |= 1u << 6;
        /* No protocol or console calls are safe after the first exit attempt. */
        exit_attempted = 1;
        status = bs->ExitBootServices(image_handle, map_key);
        if (!EFI_ERROR(status)) return;
        if (status != EFI_INVALID_PARAMETER) break;
    }
    panic(NULL, L"ExitBootServices failed\r\n");
}

EFI_STATUS EFIAPI efi_main(EFI_HANDLE image_handle, EFI_SYSTEM_TABLE *system_table) {
    if (system_table == NULL || system_table->BootServices == NULL) {
        return EFI_INVALID_PARAMETER;
    }

    EFI_BOOT_SERVICES *bs = system_table->BootServices;
    bs->SetWatchdogTimer(0, 0, 0, NULL);
    console_puts(system_table, L"AkaOS EFI shim\r\n");
    console_puts(system_table, L"Loading kernel...\r\n");

    void *kernel_image = NULL;
    UINTN kernel_size = 0;
    EFI_STATUS status = load_kernel_image(bs, system_table, image_handle, &kernel_image, &kernel_size);
    if (EFI_ERROR(status)) {
        panic(system_table, L"Kernel load failed\r\n");
    }
    console_puts(system_table, L"Kernel file loaded\r\n");

    uint64_t entry = 0;
    int kernel_is_64bit = 0;
    status = load_kernel_elf(system_table, kernel_image, kernel_size, &entry,
                             &kernel_is_64bit);
    if (EFI_ERROR(status)) {
        panic(system_table, L"Kernel ELF load failed\r\n");
    }
    console_puts(system_table, L"Kernel ELF loaded\r\n");
    bs->FreePages((uintptr_t)kernel_image, (kernel_size + 0xFFFu) / 0x1000u);

    multiboot_info_t *mb = NULL;
    uint32_t mb_phys = 0;
    char *cmdline_buf = NULL;
    status = prepare_multiboot_info(bs, system_table, &mb, &mb_phys, &cmdline_buf);
    if (EFI_ERROR(status)) {
        panic(system_table, L"MB info alloc failed\r\n");
    }

    status = load_rootfs_module(bs, image_handle, mb);
    if (status == EFI_NOT_FOUND) {
        console_puts(system_table, L"No bundled rootfs; using kernel disk drivers\r\n");
    } else if (EFI_ERROR(status)) {
        panic(system_table, L"Bundled rootfs load failed (requires low RAM)\r\n");
    } else {
        console_puts(system_table, L"Bundled rootfs loaded\r\n");
    }

    EFI_LOADED_IMAGE_PROTOCOL *loaded_image = NULL;
    status = ((EFI_HANDLE_PROTOCOL)bs->HandleProtocol)(image_handle, (EFI_GUID *)&gEfiLoadedImageProtocolGuid, (void **)&loaded_image);
    int have_cmdline = 0;
    if (!EFI_ERROR(status) && loaded_image && loaded_image->LoadOptions && loaded_image->LoadOptionsSize > 0) {
        CHAR16 *opts = (CHAR16 *)loaded_image->LoadOptions;
        UINTN opts_len = loaded_image->LoadOptionsSize / 2;
        UINTN j = 0;
        for (UINTN i = 0; i < opts_len && j < 2047; i++) {
            if (!opts[i]) break;
            if (opts[i] >= 0x20 && opts[i] < 0x7F) {
                cmdline_buf[j++] = (char)opts[i];
            }
        }
        cmdline_buf[j] = '\0';
        if (j > 0) {
            mb->cmdline = (uint32_t)(uintptr_t)cmdline_buf;
            mb->mb_flags |= (1u << 2);
            have_cmdline = 1;
        }
    }

    if (!have_cmdline && loaded_image != NULL) {
        EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs = NULL;
        status = ((EFI_HANDLE_PROTOCOL)bs->HandleProtocol)(loaded_image->DeviceHandle, (EFI_GUID *)&gEfiSimpleFileSystemProtocolGuid, (void **)&fs);
        if (!EFI_ERROR(status) && fs) {
            status = load_cmdline_from_file(bs, fs, cmdline_buf, 2048);
            if (!EFI_ERROR(status) && cmdline_buf[0] != '\0') {
                mb->cmdline = (uint32_t)(uintptr_t)cmdline_buf;
                mb->mb_flags |= (1u << 2);
                console_puts(system_table, L"cmdline loaded from file\r\n");
            } else {
                console_puts(system_table, L"no cmdline file found\r\n");
            }
        } else {
            console_puts(system_table, L"no filesystem for cmdline\r\n");
        }
    }

    populate_acpi_rsdp(system_table, mb);
    populate_framebuffer_info(bs, system_table, mb);

    uint32_t stack_top = 0;
    status = prepare_low_stack(bs, &stack_top);
    if (EFI_ERROR(status)) {
        panic(system_table, L"Stack alloc failed\r\n");
    }

    compat_entry_t compat_entry = NULL;
    if (kernel_is_64bit) {
        /* AP startup needs a reserved, aligned page below 1 MiB. */
        EFI_PHYSICAL_ADDRESS page = 0x9ffff;
        status = bs->AllocatePages(EFI_ALLOCATE_MAX_ADDRESS, EFI_LOADER_CODE, 1, &page);
        if (!EFI_ERROR(status) && page) {
            mb->ap_start_page = (uint32_t)page;
            mb->mb_flags |= 1u << 30;
        }
    } else {
        status = prepare_compat_trampoline(bs, &compat_entry);
        if (EFI_ERROR(status)) panic(system_table, L"Low trampoline alloc failed\r\n");
    }

    console_puts(system_table, L"Exiting boot services; entering kernel...\r\n");

    /* Use the exact map snapshot whose key is passed to ExitBootServices.
     * All loader allocations are complete, so PMM cannot reclaim them. */
    exit_boot_services_or_die(system_table, image_handle, mb);

    if (kernel_is_64bit) {
        enter_kernel_long(entry, 0x2BADB002u, mb_phys, stack_top);
    } else {
        compat_entry((uint32_t)entry, 0x2BADB002u, mb_phys, stack_top);
    }
    for (;;) {
        __asm__ volatile ("hlt");
    }
}
