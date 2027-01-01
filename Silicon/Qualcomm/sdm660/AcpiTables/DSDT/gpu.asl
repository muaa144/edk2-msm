


        Device (LPIL)
        {
            Name (_HID, "LAVP0001")
            Name (_UID, Zero)
            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }
        }

        Device (MMU1)
        {
            Name (_HID, "QCOM0011")
            Name (_UID, 0x03)
            Name (_DEP, Package () { \_SB.LPIL })     // gate: LavPil fails its start on non-GPU boots
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
            Method (_CRS, 0, NotSerialized)
            {
                Return (ResourceTemplate ()
                {
                    Memory32Fixed (ReadWrite, 0x05040000, 0x00010000)   // kgsl_smmu reg = <0x5040000 0x10000>; NovaGo used 0xE000 (also enough: highest page used = CB1 page 9)
                    Interrupt (ResourceConsumer, Edge, ActiveHigh, Exclusive, ,, ) { 0x00000105 }  // SPI 229: global NS fault (shared by all SMMUs on 660; qcsmmu ignores it)
                    Interrupt (ResourceConsumer, Edge, ActiveHigh, Exclusive, ,, ) { 0x00000169 }  // SPI 329: context bank 0 (same GSIV as NovaGo MMU1 entry 2)
                    Interrupt (ResourceConsumer, Edge, ActiveHigh, Exclusive, ,, ) { 0x0000016A }  // SPI 330: context bank 1 (same GSIV as NovaGo MMU1 entry 3)
                })
            }
        }

        Device (GPU0)
        {
            
                                                                                                          
            Name (_HID, "QCOM007C")
            Name (_SUB, "WOSSTD01")
            Name (_UID, Zero)
            Name (_HRV, 0x7C)                           // NovaGo 76300
            Method (_STA, 0, NotSerialized)
            {

                Return (0x0F)

            }

            
                                                                                                               
            Name (_DEP, Package ()
            {
                \_SB.MMU1,
                \_SB.LPIL
            })

            
               
            Name (_CRS, ResourceTemplate ()
            {
                // 0: GFX_REGS. Linux 0x05000000/0x40000 (sdm660-gpu.dtsi:61); NovaGo 0x3F000 kept: same A5xx
                //    map (highest register used, 0xF810*4 = 0x3E040, is inside), stops short of SMMU 0x05040000.
                Memory32Fixed (ReadWrite, 0x05000000, 0x0003F000)
                // 1: GFX_INTERRUPT: GIC SPI 300 (sdm660-gpu.dtsi:64) -> GSIV 332 = 0x14C, as NovaGo 76336-76339.
                //    The KMD parser ignores interrupt descriptors (0x140256c64/0x140256cb4); dxgkrnl connects it to
                //    DxgkDdiInterruptRoutine. Without it no CP/fence interrupt -> every DMA buffer would time out.
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 332 }
            })

            
                                                                                                               
            Method (RESI, 0, NotSerialized)
            {
                Return (Package ()
                {
                    0x03,
                    Zero,
                    Package () { "RESOURCE", "GFX_REGS", "GRAPHICS" },        // mandatory for GRAPHICS (fn_1402a1400)
                    Package () { "RESOURCE", "GFX_INTERRUPT", "GRAPHICS" }    // name/owner of an interrupt are unused
                })
            }

            
            Method (ENGS, 0, NotSerialized)
            {
                Return (Package ()
                {
                    0x03,
                    One,                            // NovaGo 2 -> only a warning (0x140256610); value not kept
                    0x00010000,                     // -> ctx+0x1fc, only "Version 1.0" in adapter info; NovaGo 0x0033000A
                    Package ()
                    {
                        "ENGINES",
                        One,                        // must equal the number of ENGINE packages (0x140256740)
                        Package ()
                        {
                            "ENGINE",
                            "GRAPHICS",             // engine enum 0; this string is also the REGR/registry section name
                            "Adreno5X",             // backend selector (table 0x14011b520) -> A5x backend
                            Zero,                   // PMCL COMPONENT index (E+0x2a8 = ctx+0x7a0)        NovaGo: 1
                            One,                    // PSTATE_SET index of FOOTSWITCH_OVERRIDE (ctx+0x7a4) as NovaGo
                            Zero,                   // PSTATE_SET index of RESET (ctx+0x7a8, 0x140264af0)  as NovaGo
                            Package ()              // = NovaGo 76459-76483 (smmu.verify table p.4)
                            {
                                "MMUINFO",
                                "Miniport",
                                "ArmSmmuV2",
                                0x02,               // must be 1..2 (0x14025716c)
                                0x31,               // 16..64 (0x1402571b0-0x1402571b8)
                                "V8L",
                                "SMMUID",
                                ToUUID ("9833c712-3292-4ffb-b0f4-2bd20e1f7f66"),   // = qcsmmu Parameters\3 "Guid"
                                "SMMUINTERFACEID",
                                Buffer (0x10) { 0 },                                // zero -> default interface b7ddb2a6
                                Package ()
                                {
                                    "PAGETABLEUSAGE",
                                    0x03,
                                    "GraphicsGlobalPT",
                                    "GraphicsPerProcessPT",
                                    "GraphicsSecurePT"
                                }
                            },
                            Package ()
                            {
                                "PERF_CONTROLS",    // set indices 2/3 = FREQ/BW below
                                Package () { 0x02, Package () { "LimitForPassiveCooling", One } },
                                Package () { 0x03, Package () { "LimitForPassiveCooling", One } }
                            },
                            Package () { "THERMAL_DOMAINS", "GPU" },        // must be registered by TMDT
                            Package ()
                            {
                                "PROPERTIES",
                                0x03,
                                Package () { "GmemBaseAddr", Zero },
                                Package () { "GmemSize", 0x00044000 },      // A512: SZ_256K + SZ_16K (adreno-gpulist.h:298);
                                                                            // KMD default 0x80000 is too big (kmdpatch §4.2 row 20)
                                Package () { "SMMUCount", One }
                            }
                        }
                    },
                    Package ()
                    {
                        "DISPLAYS",                 // position 4 is mandatory; 0 displays accepted (0x140257d04)
                        "MDP5.x",                   // copied to ctx+0x2a88 (display block type), as NovaGo
                        Zero
                    },
                    Package ()
                    {
                        "PAGETABLES",               // every PAGETABLEUSAGE name must be here (fn_140258c68)
                        0x03,
                        
                                                                                                             
                        Package () { "GraphicsGlobalPT",     One,  Zero, One,  One,  0x0000008000000000, 0x0000000800000000 },
                        Package () { "GraphicsPerProcessPT", Zero, Zero, Zero, Zero, 0x0000000000400000, 0x0000007FFFC00000 },
                        Package () { "GraphicsSecurePT",     Zero, One,  Zero, One,  0x0000008800000000, 0x0000000040000000 }
                    }
                })
            }

            
                                                                                                                        
            Method (TMDT, 0, NotSerialized)
            {
                Return (Package ()
                {
                    One,
                    Zero,
                    Package ()
                    {
                        "THERMAL_DOMAINS",
                        One,
                        Package () { "GPU", "GPU0", Package () { "GRAPHICS" } }   // NovaGo 77136: + MDPBLT, ROTATOR
                    }
                })
            }

            
               
            Method (PMCL, 0, NotSerialized)
            {
                Return (Package ()
                {
                    0x03,
                    One,

                    0x02,

                    Package ()
                    {
                        "COMPONENT",
                        Zero,
                        ToUUID ("30bdf1b5-28f7-4c0c-ac47-273dd1401e11"),    // NovaGo GRAPHICS component GUID (77742)
                        "GRAPHICS_POWER_STATES",
                        "HW_BLOCK_GRAPHICS",
                        Package () { "ENGINE", "GRAPHICS" },
                        1,
                        0x04,
                        Package () { "FSTATE", Zero, "ALL_ON", Zero, Zero, 0x02 },

                        
                        
                        Package ()
                        {
                            "PSTATE_SET", Zero, "GRAPHICS_RESET", "*", "RESET", 0x02, Zero, Zero,
                            Package () { "PSTATE", Zero, One, 0x02 },
                            Package () { "PSTATE", One, Zero, 0x02 }
                        },
                        Package ()
                        {
                            "PSTATE_SET", One, "GRAPHICS_FOOTSWITCH_OVERRIDE", "*", "FOOTSWITCH_OVERRIDE", 0x02, One, Zero,
                            Package () { "PSTATE", Zero, One, 0x02 },
                            Package () { "PSTATE", One, Zero, 0x02 }
                        },
                        
                        Package ()
                        {
                            "PSTATE_SET", 0x02, "GRAPHICS_FREQ_CONTROL", "*", "CORE_CLOCK", One, Zero, Zero,
                            Package () { "PSTATE", Zero, 266000000, Zero, Package () { "GPU", 0x64 } }
                        },
                        Package ()
                        {
                            "PSTATE_SET", 0x03, "GRAPHICS_BW_CONTROL", "*", "BANDWIDTH", One, Zero, Zero,
                            Package () { "PSTATE", Zero, 800000000, Zero, Package () { "GPU", 0x64 } }
                        }
                    },

                    Package ()
                    {
                        "COMPONENT",
                        One,
                        ToUUID ("8dd40bdf-6fbd-45ed-8538-711d434b6ba1"),    // NovaGo component 10 (81930)
                        "ALWAYS_ACTIVE_WP",
                        "HW_BLOCK_NONE",
                        Package () { "UNMANAGED" },
                        One,
                        Zero,
                        Package () { "FSTATE", Zero, "ALL_ON", Zero, Zero, One }
                    }

                })
            }

            
                                                                                                                    
            Method (CHDV, 0, NotSerialized)
            {
                Return (Package () { Zero })
            }

            
               
            Method (REGR, 0, NotSerialized)
            {
                Return (Package ()
                {
                    Package () { "ForceMaxPerf", Zero },
                    Package () { "ForceActive", One },                  // CHANGED (NovaGo 0): hold GRAPHICS active
                    Package () { "DeferForceActive", Zero },            // ADDED (KMD default 1, 0x1402590d4): take the
                                                                        // ForceActive reference already at STARTED
                                                                        // (0x140005cfc-0x140005d28)
                    Package () { "PreventPowerCollapse", One },         // CHANGED (NovaGo 0)
                    Package () { "DisableThermalMitigation", Zero },
                    Package () { "DisableTzMDSSRestore", One },         // as NovaGo: no TZ MDSS restore
                    Package () { "UseLowPTForGfxPerProcess", One },
                    Package () { "DisableCDI", Zero },
                    Package () { "GPU64bAddrEnabled", One },
                    Package () { "MaxPreemptionOffsets", 0x80 },
                    Package () { "SupportsSecureInAperture", One },
                    Package () { "ZeroFlagSupportInPTE", One },
                    Package () { "SecureCarveoutSize", Zero },          // CHANGED (NovaGo 0x4C00000): no 76 MB contiguous
                                                                        // carve-out at start (fn_140294190)
                    Package () { "SupportsCacheCoherency", One },
                    Package () { "KeepUefiBuffer", Zero },              // CHANGED (NovaGo 1): with 1 and no POST frame
                                                                        // buffer handed over, fn_140294770 returns
                                                                        // 0xC0000001 -> StartDevice fails (0x14028ac44)
                    Package ()
                    {
                        "GRAPHICS",                                     // section = ENGINE[1] (fn_140266128 "%s\%s")
                        Package () { "ForceActive", One },              // ADDED: per-engine override (0x1402595c8)
                        Package () { "PreventPowerCollapse", One },     // ADDED: per-engine override (0x140259630)
                        Package ()
                        {
                            "DCVS",
                            Package () { "Enable", Zero },              // CHANGED (NovaGo 1); only ==1 enables (0x1402a184c)
                            Package () { "IncreaseFilterBw", 0x00020000 },
                            Package () { "DecreaseFilterBw", 0x3333 },
                            Package () { "TargetBusyPct", 0x55 },
                            Package () { "SampleRate", 0x3C },
                            Package () { "TargetBusyPctOffscreen", 0x4B },
                            Package () { "SampleRateOffscreen", 0x14 },
                            Package () { "GpuResetValue", 0x11490C80 },
                            Package () { "BusResetValue", 0x08FC }
                        },
                        Package ()
                        {
                            "A5x",                                      // fn_1402aa6d0, value == 1 sets the e6c bit
                            Package () { "DisableSpCollapse", One },    // CHANGED (NovaGo 0): bit0, GPMU-only consumer
                            Package () { "DisableTpCollapse", One },    // ADDED: bit1, GPMU-only consumer
                            Package () { "DisableRbCcuCollapse", One }, // CHANGED (NovaGo 0): bit2
                            Package () { "DisableDcs", One },           // CHANGED (NovaGo "DisableDCS" 0): bit3
                            Package () { "DisableICG", One },           // CHANGED (NovaGo 0): bit5, no A506 HWCG table (kmdpatch R1)
                            Package () { "DisableGpmuCG", One },        // CHANGED (NovaGo 0): bit6, A512 has no GPMU
                            Package () { "EnableFallbackToDisableSecureMode", Zero }   // bit11 = 0 (kmdpatch §5.2)
                        }
                    },
                    Package ()
                    {
                        "DISPLAY",                                      // read at 0x14028b7cc / 0x14028b820
                        Package () { "DisableRotator", One },           // CHANGED (NovaGo 0): engine not described
                        Package () { "DisableMDPBLT", One },
                        Package () { "EnableOEMDriverDependency", Zero },
                        Package () { "EnableBridgeDriverDependency", Zero }
                    }
                })
            }
        }

        Device (LAVD)
        {
            Name (_HID, "LAVV0001")
            Name (_UID, Zero)
            Name (_CLS, Package (0x03) { 0x03, 0x00, 0x00 })     // display controller, VGA-compatible
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
            // dxgkrnl!DpiFdoDetectPostDevice: the adapter is "the POST device" (and BasicDisplay may start on it,
            // otherwise AddDevice fails with STATUS_GRAPHICS_NOT_POST_DEVICE_DRIVER / code 31) only when one memory
            // resource of the node covers the whole boot framebuffer (0x9D400000, 1080x2340x4). Proven live 2026-11-15.
            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x9D400000, 0x02400000)     // "Display Reserved" of the UEFI memory map
            })
        }
