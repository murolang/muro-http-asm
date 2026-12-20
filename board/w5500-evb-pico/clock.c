#include "rp2040.h"

/* Bring RP2040 from reset ROSC to 125 MHz clk_sys and 125 MHz clk_peri
   from the 12 MHz crystal oscillator on W5500-EVB-Pico:
     VCO = 12 MHz * 125 / 1 = 1500 MHz
     PLL_SYS = 1500 MHz / (6 * 2) = 125 MHz */

void rp2040_reset_unreset(uint32_t mask) {
  RESETS_RESET_SET = mask;
  RESETS_RESET_CLR = mask;
  while ((RESETS_DONE & mask) != mask) {
  }
}

void rp2040_clock_init(void) {
  /* Disable clock resus before switching clock sources. */
  CLK_SYS_RESUS = 0u;

  /* Start the 12 MHz XOSC with a ~1 ms startup delay (47 * 256 cycles). */
  XOSC_STARTUP = 47u;
  XOSC_CTRL = XOSC_ENABLE_1_15MHZ;
  while ((XOSC_STATUS & XOSC_STATUS_STABLE) == 0u) {
  }

  /* Switch clk_ref to XOSC (src = 2) and park clk_sys on clk_ref (src = 0). */
  CLK_REF_CTRL = 2u;
  while ((CLK_REF_SELECTED & (1u << 2)) == 0u) {
  }
  CLK_SYS_CTRL = 0u;
  while ((CLK_SYS_SELECTED & 1u) == 0u) {
  }

  /* Reset and configure PLL_SYS for 125 MHz. */
  rp2040_reset_unreset(RESET_PLL_SYS);
  PLL_SYS_CS = 1u; /* REFDIV = 1 */
  PLL_SYS_FBDIV_INT = 125u;
  /* Power on main PLL + VCO; keep post-dividers powered down until locked. */
  PLL_SYS_PWR = PLL_PWR_POSTDIVPD;
  while ((PLL_SYS_CS & PLL_CS_LOCK) == 0u) {
  }
  PLL_SYS_PRIM = (6u << 16) | (2u << 12); /* POSTDIV1 = 6, POSTDIV2 = 2 */
  PLL_SYS_PWR = 0u;

  /* Switch clk_sys to clksrc_pll_sys (auxsrc = 0, src = 1). */
  CLK_SYS_DIV = 1u << 8;
  CLK_SYS_CTRL = 0u; /* AUXSRC = 0 (pll_sys) while still on clk_ref */
  CLK_SYS_CTRL = 1u; /* SRC = 1 (clksrc_clk_sys_aux) */
  while ((CLK_SYS_SELECTED & (1u << 1)) == 0u) {
  }

  /* Enable clk_peri sourced from clk_sys (125 MHz) for UART0 and SPI0. */
  CLK_PERI_CTRL = (1u << 11);

  /* Enable 1 MHz watchdog tick from 12 MHz XOSC. */
  WATCHDOG_TICK = (1u << 9) | 12u;

  /* Release IO_BANK0 and PADS_BANK0 from reset for GPIO setup. */
  RESETS_RESET_CLR = RESET_IO_BANK0 | RESET_PADS_BANK0;
  while ((RESETS_DONE & (RESET_IO_BANK0 | RESET_PADS_BANK0)) !=
         (RESET_IO_BANK0 | RESET_PADS_BANK0)) {
  }
}
