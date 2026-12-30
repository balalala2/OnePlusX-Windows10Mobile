DefinitionBlock ("wifi_c1_frag.aml", "DSDT", 2, "ONYX  ", "WIFIC1  ", 1)
{
    Scope(\_SB_)
    {
        Device(SMD0)
        {
            Name(_HID, "QCOM2407")
            Name(_UID, Zero)
            Method(_CRS, 0x0, NotSerialized)
            {
                Name(RBUF, Buffer(0x83)
                {
	0x86, 0x09, 0x00, 0x01, 0x00, 0x00, 0xa0, 0x0f, 0x00, 0x00, 0x20, 0x00,
	0x86, 0x09, 0x00, 0x01, 0x00, 0x40, 0x48, 0xfd, 0x00, 0x10, 0x00, 0x00,
	0x86, 0x09, 0x00, 0x01, 0xf0, 0x2f, 0x80, 0xfe, 0x10, 0x00, 0x00, 0x00,
	0x86, 0x09, 0x00, 0x01, 0x08, 0x10, 0x01, 0xf9, 0x04, 0x00, 0x00, 0x00,
	0x89, 0x06, 0x00, 0x03, 0x01, 0x39, 0x00, 0x00, 0x00, 0x89, 0x06, 0x00,
	0x03, 0x01, 0xbc, 0x00, 0x00, 0x00, 0x89, 0x06, 0x00, 0x03, 0x01, 0xae,
	0x00, 0x00, 0x00, 0x89, 0x06, 0x00, 0x03, 0x01, 0x3b, 0x00, 0x00, 0x00,
	0x89, 0x06, 0x00, 0x03, 0x01, 0xbe, 0x00, 0x00, 0x00, 0x89, 0x06, 0x00,
	0x03, 0x01, 0xaf, 0x00, 0x00, 0x00, 0x89, 0x06, 0x00, 0x03, 0x01, 0x3a,
	0x00, 0x00, 0x00, 0x89, 0x06, 0x00, 0x03, 0x01, 0xbd, 0x00, 0x00, 0x00,
	0x89, 0x06, 0x00, 0x03, 0x01, 0xb0, 0x00, 0x00, 0x00, 0x79, 0x00
                })
                Return(RBUF)
            }
            Method(INTR, 0x0, NotSerialized)
            {
                Name(RBUF, Package(0x28)
                {
                    0x3,
                    0x3,
                    0x3,
                    0x3,
                    One,
                    0xf9011008,
                    0x1000,
                    Zero,
                    0x2,
                    0xf9011008,
                    0x100,
                    Zero,
                    0x4,
                    0xf9011008,
                    0x20000,
                    Zero,
                    One,
                    0xf9011008,
                    0x4000,
                    Zero,
                    0x2,
                    0xf9011008,
                    0x400,
                    Zero,
                    0x4,
                    0xf9011008,
                    0x40000,
                    Zero,
                    One,
                    0xf9011008,
                    0x2000,
                    Zero,
                    0x2,
                    0xf9011008,
                    0x200,
                    Zero,
                    0x3,
                    0xf9011008,
                    0x80000,
                    Zero
                })
                Return(RBUF)
            }
        }
        Device(IPC0)
        {
            Name(_DEP, Package(One)
            {
                \_SB_.SMD0
            })
            Name(_HID, "QCOM240A")
        }
        Device(SCM0)
        {
            
            Name(_HID, "QCOM2402")
            Name(_UID, Zero)
            Method(_CRS, 0x0, NotSerialized)
            {
                Name(RBUF, Buffer(0x26)
                {
	0x86, 0x09, 0x00, 0x01, 0x30, 0x58, 0x80, 0xfe, 0x04, 0x00, 0x00, 0x00,
	0x86, 0x09, 0x00, 0x01, 0x00, 0x00, 0x40, 0x01, 0x00, 0xd0, 0x03, 0x00,
	0x86, 0x09, 0x00, 0x01, 0x00, 0xd0, 0x43, 0x01, 0x00, 0x30, 0x00, 0x00,
	0x79, 0x00
                })
                Return(RBUF)
            }
            Method(GCFG, 0x0, NotSerialized)
            {
                Name(SCFG, Package(0x0)
                {
                })
                Return(SCFG)
            }
        }
        Device(PILC)
        {
            Name(_DEP, Package(One)
            {
                \_SB_.SCM0
            })
            Name(_HID, "QCOM2429")
            Name(IMEM, Package(0x1)
            {
                Package(0x2)
                {
                    0xfe805000,
                    0x94c
                }
            })
        }
        Device(RIVA)
        {
            Name(_DEP, Package(0x2)
            {
                \_SB_.PILC,
                \_SB_.SMD0
            })
            Name(_HID, "QCOM242A")
            Method(CHLD, 0x0, NotSerialized)
            {
                Return(Package(0x3)
                {
                    Package(0x4)
                    {
                        "QWCN\\QCOM245D",
                        0x41,
                        One,
                        One
                    },
                    Package(0x4)
                    {
                        "QWCN\\QCOM2450",
                        0x12,
                        One,
                        One
                    },
                    Package(0x4)
                    {
                        "QWCN\\QCOM2150",
                        0x25,
                        One,
                        One
                    }
                })
            }
            Method(_CRS, 0x0, NotSerialized)
            {
                Name(RBUF, Buffer(0xb)
                {
	0x89, 0x06, 0x00, 0x03, 0x01, 0xb5, 0x00, 0x00, 0x00, 0x79, 0x00
                })
                Return(RBUF)
            }
            Device(BTH0)
            {
                Name(_ADR, Zero)
            }
            Device(QWLN)
            {
                Name(_ADR, One)
                Name(_PRW, Package(0x2)
                {
                    Zero,
                    Zero
                })
                Name(_S0W, 0x2)
                Name(_S4W, 0x2)
                Method(_CRS, 0x0, NotSerialized)
                {
                    Name(RBUF, Buffer(0x20)
                    {
	0x86, 0x09, 0x00, 0x01, 0x00, 0x00, 0x00, 0xfb, 0x00, 0x00, 0x00, 0x01,
	0x89, 0x06, 0x00, 0x19, 0x01, 0xb2, 0x00, 0x00, 0x00, 0x89, 0x06, 0x00,
	0x01, 0x01, 0xb1, 0x00, 0x00, 0x00, 0x79, 0x00
                    })
                    Return(RBUF)
                }
                Method(_PS0, 0x0, NotSerialized)
                {
                }
                Method(_PS1, 0x0, NotSerialized)
                {
                }
                Method(_PS2, 0x0, NotSerialized)
                {
                }
                Method(_PS3, 0x0, NotSerialized)
                {
                }
            }
            Device(FMT0)
            {
                Name(_ADR, 0x2)
            }
        }
    }
}
