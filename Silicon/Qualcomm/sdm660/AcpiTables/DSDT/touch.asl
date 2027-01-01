//
// H7000 (SDM660) Windows on ARM touch stack ACPI description.
//
// Modeled after the SDM636 "Blackbolt" reference DSDT used by
// Mi Max 3 WOA (Project-Silicium/Silicium-ACPI) where the Qualcomm
// Windows drivers qckmbam660 / qci2c660 / qcgpio660 are known to work.
//
//   BAM3 : BLSP1 BAM, base 0x0C144000 len 0x1F000, SPI 238 -> GSIV 0x10E
//   I2C1 : BLSP1 QUP1 I2C, base 0x0C175000 len 0x600, SPI 95 -> GSIV 0x7F
//   GIO0 : TLMM, base 0x03000000 len 0x00C00000, SPI 208 -> GSIV 0xF0
//   TSC0 : FocalTech FT3518 on I2C1 addr 0x38, INT = TLMM GPIO 67
//
// The touch device HID "FTSC3518" matches the H7000 Windows HID minidriver.
// (Pre-OS touch reset / clock / pin init is done by H7000TscInitDxe.)
//

Device (BAM3)
{
    Name (_HID, "QCOM6012")
    Name (_UID, 3)
    Name (_CCA, 0)

    Name (_CRS, ResourceTemplate ()
    {
        Memory32Fixed (ReadWrite, 0x0C144000, 0x0001F000)
        Interrupt (ResourceConsumer, Edge, ActiveHigh, Exclusive, ,, ) { 0x10E }
    })

    Method (_SUB, 0, NotSerialized) { Return (\_SB.PSUB) }
    Method (_STA, 0, NotSerialized) { Return (0x0F) }
}

Device (I2C1)
{
    Name (_HID, "QCOM601F")
    Name (_DEP, Package () { \_SB.BAM3 })
    Name (_UID, 1)

    Name (_CRS, ResourceTemplate ()
    {
        Memory32Fixed (ReadWrite, 0x0C175000, 0x00000600)
        Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, ,, ) { 0x7F }
    })

    // Kept for parity with the QCOM reference DSDT (unused by qci2c660).
    Name (FNOC, Buffer ()
    {
        0x04, 0x00, 0x00, 0x40, 0x14, 0x0C, 0x0B,
        0x0A, 0x00, 0x04, 0x00, 0xF8, 0x24, 0x01
    })

    Method (_SUB, 0, NotSerialized) { Return (\_SB.PSUB) }
    Method (_STA, 0, NotSerialized) { Return (0x0F) }
}

Device (GIO0)
{
    Name (_HID, "QCOM6016")
    Name (_UID, 0)
    Name (GABL, 0)

    Name (_CRS, ResourceTemplate ()
    {
        Memory32Fixed (ReadWrite, 0x03000000, 0x00C00000)
        Interrupt (ResourceConsumer, Level, ActiveHigh, Shared, ,, ) { 0xF0 }
        Interrupt (ResourceConsumer, Level, ActiveHigh, Shared, ,, ) { 0xF0 }
        Interrupt (ResourceConsumer, Level, ActiveHigh, Shared, ,, ) { 0xF0 }
    })

    Name (OFNI, Buffer () { 0x72, 0x00 })

    Method (_REG, 2, NotSerialized)
    {
        If (Arg0 == 8)
        {
            GABL = Arg1
        }
    }

    Method (_SUB, 0, NotSerialized) { Return (\_SB.PSUB) }
    Method (_STA, 0, NotSerialized) { Return (0x0F) }
}

Device (TSC0)
{
    Name (_HID, "FTSC3518")
    Name (_DEP, Package () { \_SB.GIO0, \_SB.I2C1 })

    Name (_CRS, ResourceTemplate ()
    {
        I2cSerialBus (0x38, ControllerInitiated, 0x00061A80, AddressingMode7Bit, "\\_SB.I2C1", 0x00, ResourceConsumer, , )
        GpioInt (Edge, ActiveLow, Exclusive, PullNone, 0x0000, "\\_SB.GIO0", 0x00, ResourceConsumer, , ) { 0x43 }
    })

    Method (_SUB, 0, NotSerialized) { Return (\_SB.PSUB) }
    Method (_STA, 0, NotSerialized) { Return (0x0F) }
}
