/* SPDX-License-Identifier: GPL-2.0-only */

#include <CCX/CcxClass-api.h>
#include <CCX/Common/CcxApic.h>
#include <DF/DfClass-api.h>
#include <FCH/Common/FchCommon.h>
#include <FCH/Common/FchCore/FchHwAcpi/FchAoacLib.h>
#include <FCH/FchIsa-api.h>
#include <FCH/FchUsb-api.h>
#include <FCH/Tacoma/FchCore/FchUsb/FchUsbOemTc.h>
#include <Tacoma/FchCore/FchUsb/FchUsbRegTc.h>
#include <Nbio/NbioClass-api.h>
#include <RcMgr/DfX/RcManager-api.h>
#include <amdblocks/iomap.h>
#include <amdblocks/reset.h>
#include <bootstate.h>
#include <cbmem.h>
#include <cpu/amd/microcode.h>
#include <cpu/cpu.h>
#include <cpu/x86/smm.h>
#include <console/console.h>
#include <device/device.h>
#include <soc/amd/phoenix/chip.h>
#include <soc/aoac_defs.h>
#include <soc/iomap.h>
#include <string.h>
#include <static.h>
#include <stdio.h>
#include <xSIM-api.h>

#include "../opensil.h"
#include "include/context.h"

SIL_CONTEXT opensil_context(void)
{
	SIL_CONTEXT ctx = {
		.ApobBaseAddress = CONFIG_PSP_APOB_DRAM_ADDRESS,
		.SilMemBaseAddress = (uintptr_t)cbmem_find(CBMEM_ID_AMD_OPENSIL),
	};

	if (!ctx.SilMemBaseAddress)
		die("openSIL cbmem memory not found\n");
	return ctx;
}

void SIL_STATUS_report(const char *function, const int status)
{
	const int log_level = status == SilPass ? BIOS_DEBUG : BIOS_ERR;
	const char *error_string = "Unknown error";

	const struct error_string_entry {
		SIL_STATUS status;
		const char *string;
	} errors[] = {
		{SilPass, "SilPass"},
		{SilUnsupportedHardware, "SilUnsupportedHardware"},
		{SilUnsupported, "SilUnsupported"},
		{SilInvalidParameter, "SilInvalidParameter"},
		{SilAborted, "SilAborted"},
		{SilOutOfResources, "SilOutOfResources"},
		{SilNotFound, "SilNotFound"},
		{SilOutOfBounds, "SilOutOfBounds"},
		{SilDeviceError, "SilDeviceError"},
		{SilResetRequestColdImm, "SilResetRequestColdImm"},
		{SilResetRequestColdDef, "SilResetRequestColdDef"},
		{SilResetRequestWarmImm, "SilResetRequestWarmImm"},
		{SilResetRequestWarmDef, "SilResetRequestWarmDef"},
	};

	int i;
	for (i = 0; i < ARRAY_SIZE(errors); i++) {
		if (errors[i].status == status)
			error_string = errors[i].string;
	}
	printk(log_level, "%s returned %d (%s)\n", function, status, error_string);
}

static void setup_rc_manager_default(SIL_CONTEXT *SilContext)
{
	DFX_RCMGR_INPUT_BLK *rc_mgr_input_block = SilFindStructure(SilContext, SilId_RcManager, 0);

	if (!rc_mgr_input_block) {
		printk(BIOS_ERR, "OpenSIL: RC Manager block not found\n");
		return;
	}

	/* Let openSIL distribute the resources to the different PCI roots */
	rc_mgr_input_block->SetRcBasedOnNv = false;

	/* Consumer platform, 1 RootBridge/Socket */
	rc_mgr_input_block->SocketNumber = 1;
	rc_mgr_input_block->RbsPerSocket = 1;
	rc_mgr_input_block->PciExpressBaseAddress = CONFIG_ECAM_MMCONF_BASE_ADDRESS;
	rc_mgr_input_block->BottomMmioReservedForPrimaryRb = 4ull * GiB - 32 * MiB;
	rc_mgr_input_block->MmioSizePerRbForNonPciDevice = 16 * MiB;

	rc_mgr_input_block->MmioAbove4GLimit = IOMMU_RESERVED_MMIO_BASE;
	rc_mgr_input_block->Above4GMmioSizePerRbForNonPciDevice = 0;
	/* Keep MMIO out of the hole below 1 TiB and below the limit SME reduces. */
	rc_mgr_input_block->AmdFabric1TbRemap = 1;
	rc_mgr_input_block->AmdSmee = true;
}

/* USB block */
static FCH_TC_USB_OEM_PLATFORM_TABLE usb_oem_platform_table;

static void fill_usb2_phy(FCH_USB20_PHY *dst, const struct fch_usb2_phy *src)
{
	dst->COMPDISTUNE = src->compdistune;
	dst->PLLBTUNE = src->pllbtune;
	dst->PLLITUNE = src->pllitune;
	dst->PLLPTUNE = src->pllptune;
	dst->SQRXTUNE = src->sqrxtune;
	dst->TXFSLSTUNE = src->txfslstune;
	dst->TXPREEMPAMPTUNE = src->txpreempamptune;
	dst->TXPREEMPPULSETUNE = src->txpreemppulsetune;
	dst->TXRISETUNE = src->txrisetune;
	dst->TXVREFTUNE = src->txvreftune;
	dst->TXHSXVTUNE = src->txhsxvtune;
	dst->TXRESTUNE = src->txrestune;
}

static void fill_usb3_phy(FCH_USB3_PHY *dst, const struct fch_usb3_phy *src)
{
	dst->TX_TERM_CTRL = src->tx_term_ctrl;
	dst->RX_TERM_CTRL = src->rx_term_ctrl;
	dst->TX_VBOOST_LVL_EN = src->tx_vboost_lvl_en;
	dst->TX_VBOOST_LVL = src->tx_vboost_lvl;
}

static void init_usb_oem_table_header(FCH_TC_USB_OEM_PLATFORM_TABLE *tbl)
{
	memset(tbl, 0, sizeof(*tbl));
	tbl->Version_Major = FCH_XHCI_VERSION_MAJOR_TC;
	tbl->Version_Minor = FCH_XHCI_VERSION_MINOR_TC;
	tbl->TableLength = sizeof(*tbl);
}

static void fill_usb_oem_table(FCH_TC_USB_OEM_PLATFORM_TABLE *tbl,
			       const struct usb_phy_config *phy)
{
	size_t i;

	init_usb_oem_table_header(tbl);

	for (i = 0; i < USB2_PORT_COUNT; i++)
		fill_usb2_phy(&tbl->Usb20PhyPort[i], &phy->Usb2PhyPort[i]);
	for (i = 0; i < USB3_PORT_COUNT; i++)
		fill_usb3_phy(&tbl->Usb3PhyPort[i], &phy->Usb3PhyPort[i]);

	tbl->BatteryChargerEnable = phy->BatteryChargerEnable;
	tbl->PhyP3CpmP4Support = phy->PhyP3CpmP4Support;
	for (i = 0; i < USBC_COMBO_PHY_COUNT; i++)
		tbl->ComboPhyStaticConfig[i] = phy->ComboPhyStaticConfig[i] & 0xf;
	/* openSIL passes Reserved1 to the PHY setup as the USB4 PHY settings. */
	memcpy(tbl->Reserved1, phy->Usb4Phy, sizeof(tbl->Reserved1));
}

#define NUM_XHCI_CONTROLLERS 4
#define NUM_USB4_CONTROLLERS 2

/* The port disable bits of USB4 controller n */
#define USB4_USB2_PORT_DISABLE(n)	(1 << (8 + 4 * (n)))
#define USB4_USB3_PORT_DISABLE(n)	(1 << (4 + 2 * (n)))

static void configure_usb(SIL_CONTEXT *SilContext)
{
	struct device *usb_ctrlr[NUM_XHCI_CONTROLLERS] = {
		DEV_PTR(xhci_0),
		DEV_PTR(xhci_1),
		DEV_PTR(usb4_xhci_0),
		DEV_PTR(usb4_xhci_1)
	};

	struct device *usb4_rt[NUM_USB4_CONTROLLERS] = {
		DEV_PTR(usb4_router_0),
		DEV_PTR(usb4_router_1)
	};

	struct device *usb4_pcie[NUM_USB4_CONTROLLERS] = {
		DEV_PTR(usb4_pcie_bridge_0),
		DEV_PTR(usb4_pcie_bridge_1)
	};

	/* In coreboot the USB4 ports are first in order, but openSIL expects the opposite */
	struct device *usb2_ports[USB2_PORT_COUNT] = {
		DEV_PTR(usb2_port2),
		DEV_PTR(usb2_port3),
		DEV_PTR(usb2_port4),
		DEV_PTR(usb2_port5),
		DEV_PTR(usb2_port6),
		DEV_PTR(usb2_port7),
		DEV_PTR(usb2_port0),
		DEV_PTR(usb2_port1)
	};

	struct device *usb3_ports[USB3_PORT_COUNT] = {
		DEV_PTR(usb3_port2),
		DEV_PTR(usb3_port3),
		DEV_PTR(usb3_port7)
	};

	struct device *usb4_xhci_ports[NUM_USB4_CONTROLLERS] = {
		DEV_PTR(usb3_port0),
		DEV_PTR(usb3_port1)
	};

	const struct usb_port_map {
		uint8_t usb2_ports;
		uint8_t usb3_ports;
	} usb_port_map[NUM_XHCI_CONTROLLERS] = {
		{ 5, 2 },
		{ 1, 1 },
		{ 1, 1 },
		{ 1, 1 }
	};

	const struct soc_amd_phoenix_config *cfg = config_of_soc();
	FCHUSB_INPUT_BLK *fch_usb_data = SilFindStructure(SilContext, SilId_FchUsb, 0);

	if (!fch_usb_data) {
		printk(BIOS_ERR, "OpenSIL: FCH USB block not found\n");
		return;
	}

	fch_usb_data->Xhci0Enable = is_dev_enabled(usb_ctrlr[0]);
	fch_usb_data->Xhci1Enable = is_dev_enabled(usb_ctrlr[1]);
	fch_usb_data->Usb4Host[0].Usb3HCDisable = !is_dev_enabled(usb_ctrlr[2]);
	fch_usb_data->Usb4Host[1].Usb3HCDisable = !is_dev_enabled(usb_ctrlr[3]);
	fch_usb_data->Usb4Host[0].HostEnable = is_dev_enabled(usb4_rt[0]);
	fch_usb_data->Usb4Host[1].HostEnable = is_dev_enabled(usb4_rt[1]);
	fch_usb_data->Usb4Host[0].PcieAdpHidden = !is_dev_enabled(usb4_pcie[0]);
	fch_usb_data->Usb4Host[1].PcieAdpHidden = !is_dev_enabled(usb4_pcie[1]);
	if (fch_usb_data->Usb4Host[0].PcieAdpHidden)
		fch_usb_data->Usb4Host[0].PcieTunnelingDisable = 1;
	if (fch_usb_data->Usb4Host[1].PcieAdpHidden)
		fch_usb_data->Usb4Host[1].PcieTunnelingDisable = 1;

	/* USB3 overcurrent fields follow this controller's USB2 fields. */
	uint32_t oc_pins, mask, shift;
	for (int i = 0; i < NUM_XHCI_CONTROLLERS; i++) {
		oc_pins = 0xffffffff;
		memcpy(&oc_pins, &cfg->usb2_oc_pins[i], sizeof(cfg->usb2_oc_pins[i]));

		mask = (1 << (usb_port_map[i].usb2_ports * 4)) - 1;
		fch_usb_data->XhciOCpinSelect[i].OcPinSelect &= ~mask;
		fch_usb_data->XhciOCpinSelect[i].OcPinSelect |= oc_pins & mask;

		oc_pins = 0xffffffff;
		memcpy(&oc_pins, &cfg->usb3_oc_pins[i], sizeof(cfg->usb3_oc_pins[i]));

		mask = (1 << (usb_port_map[i].usb3_ports * 4)) - 1;
		shift = usb_port_map[i].usb2_ports * 4;
		fch_usb_data->XhciOCpinSelect[i].OcPinSelect &= ~(mask << shift);
		fch_usb_data->XhciOCpinSelect[i].OcPinSelect |= (oc_pins & mask) << shift;
	}

	for (int i = 0; i < (USB2_PORT_COUNT - NUM_USB4_CONTROLLERS); i++) {
		if (!is_dev_enabled(usb2_ports[i]))
			fch_usb_data->XhciUsb2PortDisable |= (1 << i);
	}

	for (int i = 0; i < USB3_PORT_COUNT; i++) {
		if (!is_dev_enabled(usb3_ports[i]))
			fch_usb_data->XhciUsb3PortDisable |= (1 << i);
	}

	/* USB4 ports have different bit shifts */
	if (!is_dev_enabled(usb2_ports[6]))
		fch_usb_data->XhciUsb2PortDisable |= USB4_USB2_PORT_DISABLE(0);

	if (!is_dev_enabled(usb2_ports[7]))
		fch_usb_data->XhciUsb2PortDisable |= USB4_USB2_PORT_DISABLE(1);

	if (!is_dev_enabled(usb4_xhci_ports[0])) {
		fch_usb_data->XhciUsb3PortDisable |= USB4_USB3_PORT_DISABLE(0);
		fch_usb_data->Usb4Host[0].SSPortDisable |= 1;
	}

	if (!is_dev_enabled(usb4_xhci_ports[1])) {
		fch_usb_data->XhciUsb3PortDisable |= USB4_USB3_PORT_DISABLE(1);
		fch_usb_data->Usb4Host[1].SSPortDisable |= 1;
	}

	fch_usb_data->XhciOcPolarityCfgLow = cfg->polarity_cfg_low;
	fch_usb_data->Usb3PortForceGen1 = cfg->usb3_force_gen1.raw;

	if (!cfg->usb_phy_custom)
		return;

	fill_usb_oem_table(&usb_oem_platform_table, &cfg->usb_phy);
	fch_usb_data->OemUsbConfigurationTable = (uint64_t)(uintptr_t)&usb_oem_platform_table;
}

static void setup_data_fabric_default(SIL_CONTEXT *SilContext)
{
	DFCLASS_INPUT_BLK *df_input_block = SilFindStructure(SilContext, SilId_DfClass, 0);

	if (!df_input_block) {
		printk(BIOS_ERR, "OpenSIL: Data Fabric block not found\n");
		return;
	}

	df_input_block->AmdPciExpressBaseAddress = CONFIG_ECAM_MMCONF_BASE_ADDRESS;
}

/* FchDeviceEnableMap bits without an AOAC device */
#define FCH_DEV_MAP_LPC		4
#define FCH_DEV_MAP_HFP		29
#define FCH_DEV_MAP_HID		30
#define FCH_DEV_MAP_HID2	31

#define FCH_DEV_ENABLE(dev, aoac_dev_id) \
	fch_data->FchRunTime.FchDeviceEnableMap |= \
		((DEV_PTR(dev))->enabled ? BIT_32(aoac_dev_id) : 0)
static void configure_fch_acpi(SIL_CONTEXT *SilContext)
{
	FCHHWACPI_INPUT_BLK *fch_hwacpi_data = SilFindStructure(SilContext, SilId_FchHwAcpi, 0);
	FCHCLASS_INPUT_BLK *fch_data = SilFindStructure(SilContext, SilId_FchClass, 0);
	const struct soc_amd_phoenix_config *cfg = config_of_soc();

	if (!fch_hwacpi_data || !fch_data) {
		printk(BIOS_ERR, "OpenSIL: FCH block not found\n");
		return;
	}

	fch_data->FchBldCfg.CfgSioPmeBaseAddress = 0;
	fch_data->FchBldCfg.CfgAcpiPm1EvtBlkAddr = ACPI_PM_EVT_BLK;
	fch_data->FchBldCfg.CfgAcpiPm1CntBlkAddr = ACPI_PM1_CNT_BLK;
	fch_data->FchBldCfg.CfgAcpiPmTmrBlkAddr = ACPI_PM_TMR_BLK;
	fch_data->FchBldCfg.CfgCpuControlBlkAddr = ACPI_CPU_CONTROL;
	fch_data->FchBldCfg.CfgAcpiGpe0BlkAddr = ACPI_GPE0_BLK;
	fch_data->FchBldCfg.CfgSmiCmdPortAddr = APM_CNT;

	if (!(cfg->common_config.fadt_boot_arch & ACPI_FADT_8042))
		fch_data->Misc.NoneSioKbcSupport = true;

	/* eSPI always enabled */
	fch_data->FchRunTime.FchDeviceEnableMap |= BIT_32(FCH_AOAC_DEV_ESPI);
	FCH_DEV_ENABLE(lpc_bridge, FCH_DEV_MAP_LPC);

	/* OpenSIL uses "FCH_AOAC_$DEV" throughout it's codebase, while
	 * FSP and coreboot refers to those devices as "FCH_AOAC_DEV_$I" */
	FCH_DEV_ENABLE(i2c_0, FCH_AOAC_DEV_I2C0);
	FCH_DEV_ENABLE(i2c_1, FCH_AOAC_DEV_I2C1);
	FCH_DEV_ENABLE(i2c_2, FCH_AOAC_DEV_I2C2);
	FCH_DEV_ENABLE(i2c_3, FCH_AOAC_DEV_I2C3);
	FCH_DEV_ENABLE(i3c_0, FCH_AOAC_DEV_I3C0);
	FCH_DEV_ENABLE(i3c_1, FCH_AOAC_DEV_I3C1);
	FCH_DEV_ENABLE(i3c_2, FCH_AOAC_DEV_I3C2);
	FCH_DEV_ENABLE(i3c_3, FCH_AOAC_DEV_I3C3);
	FCH_DEV_ENABLE(uart_0, FCH_AOAC_DEV_UART0);
	FCH_DEV_ENABLE(uart_1, FCH_AOAC_DEV_UART1);
	FCH_DEV_ENABLE(uart_2, FCH_AOAC_DEV_UART2);
	FCH_DEV_ENABLE(uart_3, FCH_AOAC_DEV_UART3);
	FCH_DEV_ENABLE(uart_4, FCH_AOAC_DEV_UART4);
	FCH_DEV_ENABLE(hfp, FCH_DEV_MAP_HFP);
	FCH_DEV_ENABLE(hid, FCH_DEV_MAP_HID);
	FCH_DEV_ENABLE(hid_2, FCH_DEV_MAP_HID2);

	fch_hwacpi_data->Xtal48MPadPowerSaving = true;
	fch_hwacpi_data->PwrFailShadow = (CONFIG_MAINBOARD_POWER_FAILURE_STATE == 2) ?
		3 : CONFIG_MAINBOARD_POWER_FAILURE_STATE;
}

static void configure_ccx(SIL_CONTEXT *SilContext)
{
	CCXCLASS_DATA_BLK *ccx_data = SilFindStructure(SilContext, SilId_CcxClass, 0);
	NBIOCLASS_DATA_BLOCK *nbio_data = SilFindStructure(SilContext, SilId_NbioClass, 0);
	UCODEPATCH_BIOSENTRYINFO *ucode_info;
	PSPBIOSBIN_BIOSENTRYINFO *bios_info;
        void *ucode;

	if (!ccx_data || !nbio_data) {
		printk(BIOS_ERR, "OpenSIL: CCX or NBIO block not found\n");
		return;
	}

	/* CCX and the IOMMU in NBIO each take the APIC mode. */
	if (CONFIG(XAPIC_ONLY) || CONFIG(X2APIC_LATE_WORKAROUND))
		ccx_data->CcxInputBlock.AmdApicMode = xApicMode;
	else if (CONFIG(X2APIC_ONLY))
		ccx_data->CcxInputBlock.AmdApicMode = x2ApicMode;
	else
		ccx_data->CcxInputBlock.AmdApicMode = ApicAutoMode;
	nbio_data->NbioConfigData.AmdApicMode = ccx_data->CcxInputBlock.AmdApicMode;

	ccx_data->CcxInputBlock.EnableSvmX2AVIC = true;
	ccx_data->CcxInputBlock.EnableSvmAVIC = true;
	ccx_data->CcxInputBlock.AmdCStateIoBaseAddress = ACPI_CSTATE_CONTROL;

	bios_info = &ccx_data->CcxInputBlock.PspBiosBinEntryInfo;
	bios_info->PspBiosBinBase = CONFIG_ROMSTAGE_ADDR - CONFIG_C_ENV_BOOTBLOCK_SIZE;
	bios_info->PspBiosBinSize = CONFIG_C_ENV_BOOTBLOCK_SIZE;

	ucode = amd_microcode_find();
	if (!ucode) {
		printk(BIOS_ERR, "OpenSIL: CPU microcode not found\n");
		ccx_data->CcxInputBlock.CcxLoadUcodePatch = false;
		return;
	}

	ucode_info = &ccx_data->CcxInputBlock.UcodePatchEntryInfo;
	ucode_info->UcodePatchEntryAddress = (uintptr_t)ucode;
}

static void configure_spi_dtpm(SIL_CONTEXT *SilContext)
{
	const struct soc_amd_phoenix_config *config = config_of_soc();

	if (!config->spi_dtpm)
		return;

	FCHISA_INPUT_BLK *fch_isa = SilFindStructure(SilContext, SilId_FchIsa, 0);
	if (!fch_isa) {
		printk(BIOS_ERR, "OpenSIL: FCH ISA input block not found\n");
		return;
	}

	/* The openSIL ISA interface encodes discrete TPM as 0x00. */
	fch_isa->SpiConfig.SystemTpmConfig = 0x00;
}

void setup_opensil(void)
{
	const size_t mem_req = xSimQueryMemoryRequirements();
	void *buf = cbmem_add(CBMEM_ID_AMD_OPENSIL, mem_req);

	if (!buf)
		die("Could not allocate openSIL memory in cbmem\n");

	memset(buf, 0, mem_req);

	SIL_CONTEXT SilContext;
	SilContext.ApobBaseAddress = CONFIG_PSP_APOB_DRAM_ADDRESS;
	SilContext.SilMemBaseAddress = (uintptr_t)buf;

	/* We run all openSIL timepoints in the same stage so using TP1 as argument is fine. */
	const SIL_STATUS assign_mem_ret = xSimAssignMemoryTp1(&SilContext, mem_req);
	SIL_STATUS_report("xSimAssignMemory", assign_mem_ret);
	if (assign_mem_ret != SilPass)
		die("Could not initialize openSIL input blocks\n");

	setup_rc_manager_default(&SilContext);
	setup_data_fabric_default(&SilContext);
	configure_ccx(&SilContext);
	configure_spi_dtpm(&SilContext);
	configure_fch_acpi(&SilContext);
	configure_usb(&SilContext);
}

static void opensil_entry(SIL_TIMEPOINT timepoint, SIL_CONTEXT *SilContext)
{
	SIL_STATUS ret;
	SIL_TIMEPOINT tp = (uintptr_t)timepoint;

	switch (tp) {
	case SIL_TP1:
		ret = InitializeAMDSiTp1(SilContext);
		break;
	case SIL_TP2:
		ret = InitializeAMDSiTp2(SilContext);
		break;
	case SIL_TP3:
		ret = InitializeAMDSiTp3(SilContext);
		break;
	default:
		printk(BIOS_ERR, "Unknown openSIL timepoint\n");
		return;
	}

	char opensil_function[20];
	snprintf(opensil_function, sizeof(opensil_function), "InitializeAMDSiTp%d", tp + 1);

	SIL_STATUS_report(opensil_function, ret);
	if (ret == SilResetRequestColdImm || ret == SilResetRequestColdDef) {
		printk(BIOS_INFO, "openSIL requested a cold reset\n");
		do_cold_reset();
	} else if (ret == SilResetRequestWarmImm || ret == SilResetRequestWarmDef) {
		printk(BIOS_INFO, "openSIL requested a warm reset\n");
		do_warm_reset();
	}
}

void opensil_xSIM_timepoint_1(void)
{
	SIL_CONTEXT SilContext = opensil_context();
	opensil_entry(SIL_TP1, &SilContext);
}

void opensil_xSIM_timepoint_2(void)
{
	SIL_CONTEXT SilContext = opensil_context();
	opensil_entry(SIL_TP2, &SilContext);
}

void opensil_xSIM_timepoint_3(void)
{
	SIL_CONTEXT SilContext = opensil_context();
	opensil_entry(SIL_TP3, &SilContext);
}
