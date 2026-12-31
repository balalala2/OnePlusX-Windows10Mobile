#!/usr/bin/env python3
"""
Generate hv.pl Pre-OOBE sanitization ops for live OnePlus X 15254.603 SYSTEM & SOFTWARE hives.
Strictly preserves 8.U4 v3 invariants (SAM, SECURITY, BootstrapData, ServiceAccounts, Lsa,
all OnePlus X hardware/PEP0/SIM2/Audio/ALS/SD/Wi-Fi/Touch settings) while resetting user/OOBE state.
"""
import os, re, struct, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from rh import H

SYS_IN  = sys.argv[1]
SW_IN   = sys.argv[2]
OUT_DIR = sys.argv[3]

# ---------- 1. SYSTEM Pre-OOBE ops ----------
sys_h = H(SYS_IN)
sys_ops = []
def s_set(p, nm, t, b): sys_ops.append(f"SET\t{p}\t{nm}\t{t}\t{b.hex()}")
def s_msz(p, nm, lst):  s_set(p, nm, 7, ("\0".join(lst) + "\0\0").encode("utf-16le"))
def s_sz(p, nm, v):     s_set(p, nm, 1, (v + "\0").encode("utf-16le"))
def s_delv(p, nm):      sys_ops.append(f"DELV\t{p}\t{nm}\t\t")
def s_delk(p):          sys_ops.append(f"DELK\t{p}\t\t\t")

CS = "ControlSet001\\"
CT = CS + "Control\\"
SV = CS + "Services\\"

# Trigger BootPrep on first boot of target device
s_msz(CT + "Session Manager", "BootExecuteNoPnpSync", ["BootPrep"])
if sys_h.go(CT + "BootPrep"):
    s_delk(CT + "BootPrep")
for v in ("ColdBoot", "WarmBoot", "NoLogonUISet"):
    o = sys_h.go(SV + "AccountProvSvc\\Parameters")
    if o and v.lower() in sys_h.vals(o):
        s_delv(SV + "AccountProvSvc\\Parameters", v)
if sys_h.go("HardwareConfig"):
    s_delk("HardwareConfig")
if sys_h.go(CT + "Session Manager\\AppCompatCache"):
    s_delk(CT + "Session Manager\\AppCompatCache")
for ngc_k in (CT + "Cryptography\\Ngc\\PregenKeys", CT + "Cryptography\\Ngc\\KeyTransportKey"):
    if sys_h.go(ngc_k):
        s_delk(ngc_k)

# Clean generic computer name & OnePlus X branding (remove leftover MI4LTE strings)
for ck in (CT + "ComputerName\\ComputerName", CT + "ComputerName\\ActiveComputerName"):
    if sys_h.go(ck):
        s_sz(ck, "ComputerName", "OnePlusX")
if sys_h.go(SV + "Tcpip\\Parameters"):
    s_sz(SV + "Tcpip\\Parameters", "Hostname", "OnePlusX")
    s_sz(SV + "Tcpip\\Parameters", "NV Hostname", "OnePlusX")
if sys_h.go(CT + "USBFN"):
    s_sz(CT + "USBFN", "ManufacturerString", "OnePlus")
    s_sz(CT + "USBFN", "ProductString", "OnePlus X")
for bth_svc in ("BthEnum", "bthl2cap", "BthLEEnum", "BTHPort", "RFCOMM"):
    bk = SV + bth_svc + "\\Parameters\\Policy"
    if sys_h.go(bk):
        s_sz(bk, "PM_LocalDeviceName", "OnePlus X")

# Clean any saved DHCP IP/Gateway from test network on Tcpip\Parameters\Interfaces
o_if = sys_h.go(SV + "Tcpip\\Parameters\\Interfaces")
if o_if:
    for k, sub in sys_h.subs(o_if).items():
        nm = sys_h.nk(sub)[0]
        vals = sys_h.vals(sub)
        for dv in ("DhcpIPAddress", "DhcpDefaultGateway", "DhcpServer", "DhcpNameServer", "DhcpSubnetMask", "DhcpDomain", "DhcpInterfaceOptions", "Lease", "LeaseObtainedTime", "LeaseTerminatesTime", "T1", "T2"):
            if dv.lower() in vals:
                s_delv(SV + "Tcpip\\Parameters\\Interfaces\\" + nm, vals[dv.lower()][0])

with open(os.path.join(OUT_DIR, "ops_sys_release.txt"), "w", encoding="utf-8") as f:
    f.write("\n".join(sys_ops) + "\n")
print(f"Generated ops_sys_release.txt: {len(sys_ops)} ops")

# ---------- 2. SOFTWARE Pre-OOBE ops (preserving 8.U4 v3 invariants!) ----------
n = H(SW_IN)
sw_ops = []
def SET(p, nm, t, b): sw_ops.append(f"SET\t{p}\t{nm}\t{t}\t{b.hex()}")
def dw(p, nm, v):     SET(p, nm, 4, struct.pack("<I", v))
def delv(p, nm):      sw_ops.append(f"DELV\t{p}\t{nm}\t\t")
def delk(p):          sw_ops.append(f"DELK\t{p}\t\t\t")
def kids(p, rx="."):
    o = n.go(p)
    return [n.nk(x)[0] for x in n.subs(o).values() if re.search(rx, n.nk(x)[0], re.I)] if o else []
def dkids(p, rx="."):
    for x in kids(p, rx):
        delk(p + "\\" + x)
def dvals_rx(p, rx="."):
    o = n.go(p)
    if not o: return
    for v in n.vals(o).values():
        if re.search(rx, v[0], re.I):
            delv(p, v[0])

M  = "Microsoft\\"
CV = M + "Windows\\CurrentVersion\\"
NT = M + "Windows NT\\CurrentVersion\\"

# 2a. OOBE & Provisioning state (exact 8.U5 v3 reset so OOBE + AppInstaller run and register all UWP apps!)
o_oobe = n.go(M + "Shell\\OOBE")
if o_oobe:
    oobe_del = {
        "done", "appinstallercompleted", "bmrstate", "bmrsettingsversion",
        "retaildemoflowinvoked", "isworkaccountsetup", "magnifierdefaultvalue",
        "cdmaactivationdone", "nextsection", "isnotifyregionset", "eulaaccepted",
        "fetchdatetimecompleted", "privacysettingspageaccepted", "ismsasetup",
        "oobecomplete", "oobelaunchcount", "skipmachineoobe", "skipuseroobe",
        "inprogress", "oobecompletetime", "defaultaccountcreated",
    }
    for v in n.vals(o_oobe).values():
        if v[0].lower() in oobe_del:
            delv(M + "Shell\\OOBE", v[0])
SET(M + "Shell\\OOBE", "OobeCompleteTime", 11, b"\x00" * 8)

dw(M + "PhoneProvisioner", "ColdBootDone", 0)
for v in ("PostBootDone", "PostUpdate", "CleanupDone"):
    o = n.go(M + "PhoneProvisioner")
    if o and v.lower() in n.vals(o):
        delv(M + "PhoneProvisioner", v)
dw(M + "Provisioning\\Agent", "CurrentEvent", 0)
o_pa = n.go(M + "Provisioning\\Agent")
if o_pa and "status" in n.vals(o_pa):
    delv(M + "Provisioning\\Agent", "Status")
if n.go(CV + "DataMigrationFramework\\ManagerStatus"):
    delk(CV + "DataMigrationFramework\\ManagerStatus")
for g in kids(CV + "DataMigrationFramework\\ProvisioningStatus"):
    dkids(CV + "DataMigrationFramework\\ProvisioningStatus\\" + g)
dkids(CV + "DataMigrationFramework\\MigratorStatus")
dkids(M + "Provisioning\\Results")
dkids(M + "Provisioning\\Sessions")
dvals_rx(M + "Provisioning\\Sessions")
dkids(M + "Enrollments", r"^\{?[0-9A-Fa-f]{8}-")

# Remove leftover MI4LTE branding in SOFTWARE
def s_sw_sz(p, nm, v): SET(p, nm, 1, (v + "\0").encode("utf-16le"))
for bp in (
    M + "PolicyManager\\current\\Device\\Bluetooth",
    M + "PolicyManager\\Providers\\f3d702f7-0fe2-4b80-8ec8-215ec4a090b6\\default\\Device\\Bluetooth",
):
    if n.go(bp):
        s_sw_sz(bp, "LocalDeviceName", "OnePlus X")
if n.go(M + "Phone\\PerSIMSettings\\__IMSI"):
    s_sw_sz(M + "Phone\\PerSIMSettings\\__IMSI", "WiFiCallingOperatorName", "OnePlus X")
if n.go(M + "UIX\\ProductFeatures"):
    dw(M + "UIX\\ProductFeatures", "WiFiToWLAN", 0)

MV = M + "Multivariant\\Status"
if n.go(MV + "\\CachedCRCs"): delk(MV + "\\CachedCRCs")
dvals_rx(MV, "^(CultureKeys|EmulatedMCC)$")
dw(MV, "LanguageSet", 0)

# 2b. AppModel / Appx / PackageRepository
if n.go("Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\PackageRepository"):
    delk("Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\PackageRepository")
dvals_rx(M + "PackageManager", "^StateRepositoryMigrationComplete$")
dkids(CV + "Appx\\AppxAllUserStore\\EndOfLife")

fam = set(x.lower() for x in kids(M + "SecurityManager\\AppxProfiles"))
dkids(M + "SecurityManager\\AppxProfiles")
for x in kids(M + "SecurityManager\\Applications"):
    if x.lower() in fam:
        delk(M + "SecurityManager\\Applications\\" + x)
o_apps = n.go(M + "SecurityManager\\Applications")
if o_apps and fam:
    for v in n.vals(o_apps).values():
        if v[0].startswith("S-1-15-2-") and v[1] == 7:
            items = set(v[2].decode("utf-16le", "ignore").lower().split("\0")) - {""}
            if items and items <= fam:
                delv(M + "SecurityManager\\Applications", v[0])

def clean_caps(o, p):
    if not o or not fam: return
    for v in n.vals(o).values():
        if v[1] == 7 and v[0].lower() in ("boundcapabilitymappingrequiredelements", "boundcapabilityrequiringelements"):
            l = [x for x in v[2].decode("utf-16le", "ignore").split("\0") if x]
            m = [x for x in l if x.lower() not in fam]
            if len(m) != len(l):
                if m: SET(p, v[0], 7, ("\0".join(m) + "\0\0").encode("utf-16le"))
                else: delv(p, v[0])
    for x in n.subs(o).values():
        clean_caps(x, p + "\\" + n.nk(x)[0])
clean_caps(n.go(M + "SecurityManager\\Capabilities"), M + "SecurityManager\\Capabilities")

# 2c. User Profiles / Device Identity / Wi-Fi / SMS Registrations
# NOTE: Strictly preserve BootstrapData & ServiceAccounts per 8.U4 v3!
dkids(NT + "ProfileList", "^S-1-5-21-")
dkids(CV + "SystemProtectedUserData")
dkids(M + "WcmSvc\\wifinetworkmanager\\features", "^S-1-")
dvals_rx(M + "WcmSvc\\wifinetworkmanager\\features", "^(OobeChoicesApplied|WifiPhoneBlueFeatureMigrationDone)$")
dvals_rx(M + "WcmSvc\\wifinetworkmanager\\config", "^WifiPhoneBlueOemMigrationDone$")
dkids(M + "UserManager\\Users")
dvals_rx(M + "Cryptography", "^MachineGuid$")
dkids(M + "IdentityStore\\LogonCache")
dkids(NT + "EFS\\DecryptRequest")
dkids(M + "Cellular\\SMS\\Router\\Registration\\Ids")
dvals_rx(M + "Cellular\\SMS\\Router\\Registration\\Map")
dvals_rx(M + "Cellular\\SMS\\Router\\MessageStore", "^Version$")

# 2d. Start / Store / POOM / Lock / Theme caches
dvals_rx(M + "Shell\\OEM\\Start", "^PrepinCompleted$")
dvals_rx(M + "Shell\\Start", "^(BackgroundImage|BackgroundImageOriginalPath|BackgroundMode|MrtCachedVisualTheme|RebootReason|ShutdownStartTimePerCounter|TileColumnSize)$")
dvals_rx(M + "UniStore", "^StoreVersion$")
dkids(M + "Unified Store\\HighWaterMarks")
dvals_rx(M + "POOM", "^AggregateCacheGeneration$")
dvals_rx(M + "POOM\\Indexing")
dvals_rx(CV + "AppModel\\Origins")
dw(CV + "AppModel\\StateChange", "PackageVersion", 0)
dvals_rx(CV + "AppModel\\StateRepositoryStatus", "LastUpdated$")
dvals_rx(CV + "Authentication\\LogonUI\\NgcPin", "^DeviceLock")
T = CV + "Control Panel\\Theme"
dw(T, "CurrentAccent", 0xffffffff)
dw(T, "CurrentTheme", 0xffffffff)

# Keep Developer Mode + Device Portal enabled (convenient & tested)
dw(CV + "AppModelUnlock", "AllowAllTrustedApps", 1)
dw(CV + "AppModelUnlock", "AllowDevelopmentWithoutDevLicense", 1)
dw(CV + "WebManagement\\Authentication", "Disabled", 1)

with open(os.path.join(OUT_DIR, "ops_sw_release.txt"), "w", encoding="utf-8") as f:
    f.write("\n".join(sw_ops) + "\n")
print(f"Generated ops_sw_release.txt: {len(sw_ops)} ops")

