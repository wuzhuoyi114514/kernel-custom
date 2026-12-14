#ifndef AHCI_H
#define AHCI_H

#include <stdint.h>
#include <stdbool.h>

#define AHCI_MAX_PORTS   32
#define AHCI_MAX_SLOTS   32

#define AHCI_CAP        0x00
#define AHCI_GHC        0x04
#define AHCI_IS         0x08
#define AHCI_PI         0x0C
#define AHCI_VS         0x10
#define AHCI_CCC_CTL    0x14
#define AHCI_CCC_PORTS  0x18
#define AHCI_EM_LOC     0x1C
#define AHCI_EM_CTL     0x20
#define AHCI_CAP2       0x24

#define AHCI_GHC_AE     (1u << 31)
#define AHCI_GHC_IE     (1u << 1)
#define AHCI_GHC_HR     (1u << 0)

#define AHCI_PORT_CMD  0x118

#define AHCI_PORT_SSTS 0x128
#define AHCI_PORT_SCTL 0x12C

#define AHCI_PORT_TFD  0x120
#define AHCI_PORT_SIG  0x124
#define AHCI_PORT_CI   0x138
#define AHCI_PORT_IS   0x130

#define AHCI_PORT_CMD_ST   (1u << 0)
#define AHCI_PORT_CMD_SPIN (1u << 1)
#define AHCI_PORT_CMD_POD  (1u << 2)
#define AHCI_PORT_CMD_CLO  (1u << 3)
#define AHCI_PORT_CMD_FRE  (1u << 4)
#define AHCI_PORT_CMD_CCS  0x1F
#define AHCI_PORT_CMD_FR   (1u << 14)
#define AHCI_PORT_CMD_CR   (1u << 15)

#define AHCI_PORT_IS_DHRS  (1u << 0)
#define AHCI_PORT_IS_PSS   (1u << 1)
#define AHCI_PORT_IS_DSS   (1u << 2)
#define AHCI_PORT_IS_SDBS  (1u << 3)
#define AHCI_PORT_IS_UFS   (1u << 4)
#define AHCI_PORT_IS_DPS   (1u << 5)
#define AHCI_PORT_IS_PCS   (1u << 6)
#define AHCI_PORT_IS_DIS   (1u << 7)

#define AHCI_SSTS_DET_PRESENT  0x3
#define AHCI_SSTS_IPM_ACTIVE   0x1

#define AHCI_SIG_ATA    0x00000101
#define AHCI_SIG_ATAPI  0xEB140101
#define AHCI_SIG_SEMB   0xC33C0101
#define AHCI_SIG_PORTM  0x96690101

#define AHCI_MAX_CMD_SLOTS  32
#define AHCI_MAX_PRDT_ENTRIES 16
#define AHCI_SECTOR_SIZE    512

struct ahci_port_regs {
    volatile uint32_t cmd_list_lo;
    volatile uint32_t cmd_list_hi;
    volatile uint32_t fis_lo;
    volatile uint32_t fis_hi;
    volatile uint32_t is;
    volatile uint32_t ie;
    volatile uint32_t cmd;
    volatile uint32_t reserved0;
    volatile uint32_t tfd;
    volatile uint32_t sig;
    volatile uint32_t ssts;
    volatile uint32_t sctl;
    volatile uint32_t serr;
    volatile uint32_t sact;
    volatile uint32_t ci;
    volatile uint32_t sntf;
    volatile uint32_t fbs;
    volatile uint32_t vs;
    uint32_t reserved1[14];
} __attribute__((packed));

struct ahci_cmd_header {
    uint16_t flags;
    uint16_t prdtl;
    uint32_t prdbc;
    uint32_t ctba_lo;
    uint32_t ctba_hi;
    uint32_t reserved[4];
} __attribute__((packed));

struct ahci_prdt_entry {
    uint32_t dba_lo;
    uint32_t dba_hi;
    uint32_t reserved;
    uint32_t dbc_i : 22;
    uint32_t reserved2 : 9;
    uint32_t i : 1;
} __attribute__((packed));

struct ahci_cmd_tbl {
    uint8_t cfis[64];
    uint8_t acmd[16];
    uint8_t reserved[48];
    struct ahci_prdt_entry prdt[];
} __attribute__((packed));

struct ahci_hba_port {
    volatile struct ahci_port_regs *regs;
    uint8_t *cmd_list;
    uint8_t *fis;
    uint8_t *cmd_tables[AHCI_MAX_CMD_SLOTS];
    uint32_t port_num;
    bool present;
    bool atapi;
} __attribute__((packed));

struct ahci_hba_mem {
    volatile uint32_t cap;
    volatile uint32_t ghc;
    volatile uint32_t is;
    volatile uint32_t pi;
    volatile uint32_t vs;
    volatile uint32_t ccc_ctl;
    volatile uint32_t ccc_ports;
    volatile uint32_t em_loc;
    volatile uint32_t em_ctl;
    volatile uint32_t cap2;
    volatile uint32_t bohc;
    uint8_t reserved[0x100 - 0x2C];
    volatile struct ahci_port_regs ports[AHCI_MAX_PORTS];
} __attribute__((packed));

bool ahci_init(void);
int ahci_read_sectors(uint8_t port, uint32_t lba, uint8_t *buffer, uint32_t count);
int ahci_write_sectors(uint8_t port, uint32_t lba, const uint8_t *buffer, uint32_t count);
int ahci_flush_cache(uint8_t port);
uint8_t ahci_num_present_ports(void);
uint8_t ahci_present_port(uint8_t index);

#endif
