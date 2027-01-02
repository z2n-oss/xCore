#pragma once
#include <stdint.h>
#include <xc/cdefs.h>

__XC_BEGIN_DECLS

typedef struct {
    intmax_t quot, rem;
} imaxdiv_t;

intmax_t imaxabs(intmax_t value) __XC_NOEXCEPT;
imaxdiv_t imaxdiv(intmax_t numerator, intmax_t denominator) __XC_NOEXCEPT;
intmax_t strtoimax(const char *text, char **end, int base) __XC_NOEXCEPT;
uintmax_t strtoumax(const char *text, char **end, int base) __XC_NOEXCEPT;
__XC_END_DECLS

// Match each output conversion to the compiler's target stdint.h types.
#define PRId8 __INT8_FMTd__
#define PRIi8 __INT8_FMTi__
#define PRIo8 __UINT8_FMTo__
#define PRIu8 __UINT8_FMTu__
#define PRIx8 __UINT8_FMTx__
#define PRIX8 __UINT8_FMTX__

#define PRId16 __INT16_FMTd__
#define PRIi16 __INT16_FMTi__
#define PRIo16 __UINT16_FMTo__
#define PRIu16 __UINT16_FMTu__
#define PRIx16 __UINT16_FMTx__
#define PRIX16 __UINT16_FMTX__

#define PRId32 __INT32_FMTd__
#define PRIi32 __INT32_FMTi__
#define PRIo32 __UINT32_FMTo__
#define PRIu32 __UINT32_FMTu__
#define PRIx32 __UINT32_FMTx__
#define PRIX32 __UINT32_FMTX__

#define PRId64 __INT64_FMTd__
#define PRIi64 __INT64_FMTi__
#define PRIo64 __UINT64_FMTo__
#define PRIu64 __UINT64_FMTu__
#define PRIx64 __UINT64_FMTx__
#define PRIX64 __UINT64_FMTX__

#define PRIdLEAST8 __INT_LEAST8_FMTd__
#define PRIiLEAST8 __INT_LEAST8_FMTi__
#define PRIoLEAST8 __UINT_LEAST8_FMTo__
#define PRIuLEAST8 __UINT_LEAST8_FMTu__
#define PRIxLEAST8 __UINT_LEAST8_FMTx__
#define PRIXLEAST8 __UINT_LEAST8_FMTX__

#define PRIdLEAST16 __INT_LEAST16_FMTd__
#define PRIiLEAST16 __INT_LEAST16_FMTi__
#define PRIoLEAST16 __UINT_LEAST16_FMTo__
#define PRIuLEAST16 __UINT_LEAST16_FMTu__
#define PRIxLEAST16 __UINT_LEAST16_FMTx__
#define PRIXLEAST16 __UINT_LEAST16_FMTX__

#define PRIdLEAST32 __INT_LEAST32_FMTd__
#define PRIiLEAST32 __INT_LEAST32_FMTi__
#define PRIoLEAST32 __UINT_LEAST32_FMTo__
#define PRIuLEAST32 __UINT_LEAST32_FMTu__
#define PRIxLEAST32 __UINT_LEAST32_FMTx__
#define PRIXLEAST32 __UINT_LEAST32_FMTX__

#define PRIdLEAST64 __INT_LEAST64_FMTd__
#define PRIiLEAST64 __INT_LEAST64_FMTi__
#define PRIoLEAST64 __UINT_LEAST64_FMTo__
#define PRIuLEAST64 __UINT_LEAST64_FMTu__
#define PRIxLEAST64 __UINT_LEAST64_FMTx__
#define PRIXLEAST64 __UINT_LEAST64_FMTX__

#define PRIdFAST8 __INT_FAST8_FMTd__
#define PRIiFAST8 __INT_FAST8_FMTi__
#define PRIoFAST8 __UINT_FAST8_FMTo__
#define PRIuFAST8 __UINT_FAST8_FMTu__
#define PRIxFAST8 __UINT_FAST8_FMTx__
#define PRIXFAST8 __UINT_FAST8_FMTX__

#define PRIdFAST16 __INT_FAST16_FMTd__
#define PRIiFAST16 __INT_FAST16_FMTi__
#define PRIoFAST16 __UINT_FAST16_FMTo__
#define PRIuFAST16 __UINT_FAST16_FMTu__
#define PRIxFAST16 __UINT_FAST16_FMTx__
#define PRIXFAST16 __UINT_FAST16_FMTX__

#define PRIdFAST32 __INT_FAST32_FMTd__
#define PRIiFAST32 __INT_FAST32_FMTi__
#define PRIoFAST32 __UINT_FAST32_FMTo__
#define PRIuFAST32 __UINT_FAST32_FMTu__
#define PRIxFAST32 __UINT_FAST32_FMTx__
#define PRIXFAST32 __UINT_FAST32_FMTX__

#define PRIdFAST64 __INT_FAST64_FMTd__
#define PRIiFAST64 __INT_FAST64_FMTi__
#define PRIoFAST64 __UINT_FAST64_FMTo__
#define PRIuFAST64 __UINT_FAST64_FMTu__
#define PRIxFAST64 __UINT_FAST64_FMTx__
#define PRIXFAST64 __UINT_FAST64_FMTX__

#define PRIdMAX __INTMAX_FMTd__
#define PRIiMAX __INTMAX_FMTi__
#define PRIoMAX __UINTMAX_FMTo__
#define PRIuMAX __UINTMAX_FMTu__
#define PRIxMAX __UINTMAX_FMTx__
#define PRIXMAX __UINTMAX_FMTX__

#define PRIdPTR __INTPTR_FMTd__
#define PRIiPTR __INTPTR_FMTi__
#define PRIoPTR __UINTPTR_FMTo__
#define PRIuPTR __UINTPTR_FMTu__
#define PRIxPTR __UINTPTR_FMTx__
#define PRIXPTR __UINTPTR_FMTX__

// Clang supplies binary conversions in its C23 mode.
#ifdef __UINT8_FMTb__
#define PRIb8 __UINT8_FMTb__
#define PRIB8 __UINT8_FMTB__
#define PRIb16 __UINT16_FMTb__
#define PRIB16 __UINT16_FMTB__
#define PRIb32 __UINT32_FMTb__
#define PRIB32 __UINT32_FMTB__
#define PRIb64 __UINT64_FMTb__
#define PRIB64 __UINT64_FMTB__
#define PRIbLEAST8 __UINT_LEAST8_FMTb__
#define PRIBLEAST8 __UINT_LEAST8_FMTB__
#define PRIbLEAST16 __UINT_LEAST16_FMTb__
#define PRIBLEAST16 __UINT_LEAST16_FMTB__
#define PRIbLEAST32 __UINT_LEAST32_FMTb__
#define PRIBLEAST32 __UINT_LEAST32_FMTB__
#define PRIbLEAST64 __UINT_LEAST64_FMTb__
#define PRIBLEAST64 __UINT_LEAST64_FMTB__
#define PRIbFAST8 __UINT_FAST8_FMTb__
#define PRIBFAST8 __UINT_FAST8_FMTB__
#define PRIbFAST16 __UINT_FAST16_FMTb__
#define PRIBFAST16 __UINT_FAST16_FMTB__
#define PRIbFAST32 __UINT_FAST32_FMTb__
#define PRIBFAST32 __UINT_FAST32_FMTB__
#define PRIbFAST64 __UINT_FAST64_FMTb__
#define PRIBFAST64 __UINT_FAST64_FMTB__
#define PRIbMAX __UINTMAX_FMTb__
#define PRIBMAX __UINTMAX_FMTB__
#define PRIbPTR __UINTPTR_FMTb__
#define PRIBPTR __UINTPTR_FMTB__
#endif
