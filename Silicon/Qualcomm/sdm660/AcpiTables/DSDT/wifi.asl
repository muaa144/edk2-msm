//
// H7000 (SDM660) WCN3990 WiFi platform devices
//
// Adapted from the LG G7 (judyln, SDM845) DSDT and the upstream
// edk2-msm sdm845 AcpiTables/cbsp_mproc.asl.
//
// Resources follow the H7000 device tree:
//   ADSP           0x15700000, PAS 1,  GSIV 0x0C2
//   CDSP           0x1A300000, PAS 18, GSIV 0x226
//   AMSS (modem)   0x4080000,  GSIV 0x1E0
//   WLAN           0x18800000 + 8 MiB, IOVA IPA 0xB0000000 + 64 KiB,
//                  WLAN MSA 0x85700000 + 1 MiB
//   WLAN IRQs      GIC_SPI 0x19D..0x1A2, 0x1A4..0x1A9
//   GLINK/SMP2P    APCS_IPC 0x17911008, modem/adsp/cdsp only (no SLPI)
//

//
// PLACEHOLDER TZ communication memory. The LG DSDT also carries
// 0xDEADBEEF/0xBEEFDEAD here, so the TREE driver does not rely on it.
//
Name (TCMA, 0xDEADBEEF)
Name (TCML, 0xBEEFDEAD)

//
// SCM / Trusted Execution Environment
//
Device (SCM0)
{
    Name (_HID, "QCOM0214")  // _HID: Hardware ID
    Alias (\_SB.PSUB, _SUB)
    Name (_UID, Zero)
}

Device (TREE)
{
    Name (_HID, "QCOM02BB")  // _HID: Hardware ID
    Alias (\_SB.PSUB, _SUB)
    Name (_UID, Zero)
}

//
// Reset/power enable
//
Device (RPEN)
{
    Name (_HID, "QCOM026D")  // _HID: Hardware ID
    Alias (\_SB.PSUB, _SUB)
}

//
// Peripheral Image Loader controller (qcpil850)
//
Device (PILC)
{
    Name (_HID, "QCOM023B")  // _HID: Hardware ID

    // The qcPILC driver evaluates PILX and needs the resulting method package.
    // Without these ACPI objects the driver fails its start with 0xc0000034.
    Method (PILX, 0, NotSerialized)
    {
        Return (PILP)
    }

    Name (PILP, Package (0x01)
    {
        "OPCA"
    })

    Method (ACPO, 0, NotSerialized)
    {
        Name (PKGG, Package (0x01)
        {
            Package (0x03)
            {
                Zero,
                Zero,
                ToUUID ("ba58766d-abf2-4402-88d7-90ab243f6c77")
            }
        })
        DerefOf (PKGG [Zero]) [Zero] = RMTB
        DerefOf (PKGG [Zero]) [One] = RMTX
        Return (PKGG)
    }
}

//
// GLINK + SMP2P.  H7000 has only three shared-memory edges: modem,
// ADSP and CDSP.  The fields are ordered SMP2P first, then GLINK.
//
Device (GLNK)
{
    Name (_DEP, Package (0x01)
    {
        RPEN
    })
    Name (_HID, "QCOM02F9")
    Alias (\_SB.PSUB, _SUB)
    Name (_UID, Zero)
    Method (_CRS, 0, NotSerialized)
    {
        Name (RBUF, ResourceTemplate ()
        {
            // SMP2P: modem / ADSP / CDSP
            Interrupt (ResourceConsumer, Edge, ActiveHigh, Exclusive, ,, ) { 0x000001E3 }
            Interrupt (ResourceConsumer, Edge, ActiveHigh, Exclusive, ,, ) { 0x000000BE }
            Interrupt (ResourceConsumer, Edge, ActiveHigh, Exclusive, ,, ) { 0x00000222 }
            // GLINK SMEM: modem / ADSP / CDSP
            Interrupt (ResourceConsumer, Edge, ActiveHigh, Exclusive, ,, ) { 0x000001E4 }
            Interrupt (ResourceConsumer, Edge, ActiveHigh, Exclusive, ,, ) { 0x000000BD }
            Interrupt (ResourceConsumer, Edge, ActiveHigh, Exclusive, ,, ) { 0x00000221 }
        })
        Return (RBUF)
    }
}

//
// IPC Router
//
Device (IPC0)
{
    Name (_DEP, Package (0x01)
    {
        GLNK
    })
    Name (_HID, "QCOM021C")
    Alias (\_SB.PSUB, _SUB)
}

//
// Subsystem dependency devices
//
Device (TFTP)
{
    Name (_DEP, Package (0x01)
    {
        IPC0
    })
    Name (_HID, "QCOM02F6")
    Alias (\_SB.PSUB, _SUB)
}

Device (SSDD)
{
    Name (_DEP, Package (0x02)
    {
        GLNK,
        TFTP
    })
    Name (_HID, "QCOM02D1")
    Alias (\_SB.PSUB, _SUB)
}

Device (PDSR)
{
    Name (_DEP, Package (0x02)
    {
        GLNK,
        IPC0
    })
    Name (_HID, "QCOM02CE")
    Alias (\_SB.PSUB, _SUB)
}

//
// Audio DSP (PAS 1)
//
Device (ADSP)
{
    Name (_DEP, Package (0x06)
    {
        PILC,
        GLNK,
        IPC0,
        RPEN,
        SSDD,
        PDSR
    })
    Name (_HID, "QCOM023D")
    Alias (\_SB.PSUB, _SUB)
    Method (_CRS, 0, NotSerialized)
    {
        Name (RBUF, ResourceTemplate ()
        {
            Interrupt (ResourceConsumer, Edge, ActiveHigh, Exclusive, ,, ) { 0x000000C2 }
        })
        Return (RBUF)
    }
    Method (_STA, 0, NotSerialized)
    {
        Return (0x0F)
    }
}

//
// Compute DSP (PAS 18)
//
Device (CDSP)
{
    Name (_DEP, Package (0x06)
    {
        PILC,
        GLNK,
        IPC0,
        RPEN,
        SSDD,
        PDSR
    })
    Name (_HID, "QCOM02F7")
    Alias (\_SB.PSUB, _SUB)
    Method (_CRS, 0, NotSerialized)
    {
        Name (RBUF, ResourceTemplate ()
        {
            Interrupt (ResourceConsumer, Edge, ActiveHigh, Exclusive, ,, ) { 0x00000226 }
        })
        Return (RBUF)
    }
    Method (_STA, 0, NotSerialized)
    {
        Return (0x0F)
    }
}

//
// Modem subsystem (PAS 0) and its WLAN child
//
Device (AMSS)
{
    Name (_CCA, Zero)
    Name (_DEP, Package (0x06)
    {
        PILC,
        GLNK,
        IPC0,
        RPEN,
        SSDD,
        PDSR
    })
    Name (_HID, "QCOM023E")
    Name (WLEN, One)
    Method (_STA, 0, NotSerialized)
    {
        Return (0x0F)
    }
    Method (_CRS, 0, NotSerialized)
    {
        Name (RBUF, ResourceTemplate ()
        {
            Interrupt (ResourceConsumer, Edge, ActiveHigh, Exclusive, ,, ) { 0x000001E0 }
        })
        Return (RBUF)
    }

    Device (QWLN)
    {
        Name (_ADR, Zero)
        Name (_PRW, Package (0x02)
        {
            Zero,
            Zero
        })
        Name (_S0W, 0x02)
        Name (_S4W, 0x02)
        Method (_CRS, 0, NotSerialized)
        {
            Name (RBUF, ResourceTemplate ()
            {
                // WCN3990 register block
                Memory32Fixed (ReadWrite, 0x18800000, 0x00800000)
                // WLAN IPA window
                Memory32Fixed (ReadWrite, 0xB0000000, 0x00010000)
                // WLAN MSA fixed region
                Memory32Fixed (ReadWrite, 0x85700000, 0x00100000)
                // GIC_SPI 0x19D..0x1A2, 0x1A4..0x1A9
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, ,, ) { 0x000001BD }
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, ,, ) { 0x000001BE }
                Interrupt (ResourceConsumer, Level, ActiveHigh, ExclusiveAndWake, ,, ) { 0x000001BF }
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, ,, ) { 0x000001C0 }
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, ,, ) { 0x000001C1 }
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, ,, ) { 0x000001C2 }
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, ,, ) { 0x000001C4 }
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, ,, ) { 0x000001C5 }
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, ,, ) { 0x000001C6 }
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, ,, ) { 0x000001C7 }
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, ,, ) { 0x000001C8 }
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, ,, ) { 0x000001C9 }
            })
            Return (RBUF)
        }

        Method (WMSA, 0, NotSerialized)
        {
            Return (Package (0x01)
            {
                0x00100000
            })
        }
    }
}
