#ifndef QCEL_CONFINE_MANIFEST_H
#define QCEL_CONFINE_MANIFEST_H

#include <stddef.h>
#include <stdint.h>

#define QCEL_MF_MAX_FILE 65536u
#define QCEL_MF_MAX_LINE 512u
#define QCEL_MF_MAX_BARS 6
#define QCEL_MF_MAX_MODES 8
#define QCEL_MF_MAX_ABILITIES 16
#define QCEL_MF_NAME_LEN 48
#define QCEL_MF_PATH_LEN 96

/* Typed parse results; the line number (1-based, 0 when not tied to a line) comes separately. */
enum {
    QCEL_MF_OK = 0,
    QCEL_MF_E_ARG = -1,      /* NULL argument */
    QCEL_MF_E_TOOBIG = -2,   /* file over the size limit */
    QCEL_MF_E_LINE = -3,     /* line over the length limit */
    QCEL_MF_E_NUL = -4,      /* embedded NUL */
    QCEL_MF_E_CHAR = -5,     /* control or non-ASCII byte */
    QCEL_MF_E_SYNTAX = -6,
    QCEL_MF_E_SECTION = -7,  /* unknown or repeated section, or key outside a section */
    QCEL_MF_E_KEY = -8,      /* unknown key */
    QCEL_MF_E_DUP = -9,      /* repeated key */
    QCEL_MF_E_VALUE = -10,   /* wrong type, bad range or bad format */
    QCEL_MF_E_NUM = -11,     /* malformed number or overflow */
    QCEL_MF_E_PATH = -12,    /* not absolute, or has an empty, "." or ".." component */
    QCEL_MF_E_LIST = -13,    /* too many entries, or a duplicate entry */
    QCEL_MF_E_MISSING = -14  /* a required key is absent */
};

typedef struct {
    char pci[16];             /* "0000:00:04.0" or "vvvv:dddd" */
    uint8_t bars[QCEL_MF_MAX_BARS];
    uint8_t n_bars;
    uint8_t irq_first, irq_count; /* msi:A-B gives first A, count B-A+1 */
    char path[QCEL_MF_PATH_LEN];
    uint16_t mode;            /* permission bits of the device node, default 0660 */
    uint32_t gid;             /* group of the device node, default 0 */

    char dma_pool[QCEL_MF_PATH_LEN];
    uint64_t dma_window;      /* bytes */
    uint8_t strict;           /* confine = "strict" */
    uint8_t confine_none;     /* confine = "none": no IOMMU window; the driver then needs no smmu ability */

    uint8_t has_accel;
    uint64_t max_job_cycles;
    uint32_t queue_depth, ist_priority;
    char modes[QCEL_MF_MAX_MODES][QCEL_MF_NAME_LEN];
    uint8_t n_modes;

    char secpol_type[QCEL_MF_NAME_LEN];
    char stamp[QCEL_MF_PATH_LEN]; /* the facts stamp the launcher checks before it starts the driver; "" = no check */
    char controller_type[QCEL_MF_NAME_LEN]; /* secpol type allowed to call the controller commands; "" = none */
    uint8_t has_controller_uid;
    uint32_t controller_uid;  /* used when no security policy gives clients a type */
    uint64_t f_nominal_hz;    /* nominal device clock, default 1e9: turns cycles into model time */
    char abilities[QCEL_MF_MAX_ABILITIES][QCEL_MF_NAME_LEN];
    uint8_t n_abilities;
} qcel_manifest;

/* Parses a manifest of len bytes (not necessarily NUL-terminated). On error *out is zeroed and
   *err_line (if non-NULL) is the offending line. */
int qcel_manifest_parse(const char *buf, size_t len, qcel_manifest *out, unsigned *err_line);

#endif
