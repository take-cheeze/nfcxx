#!/usr/bin/env bash
# Check the Win32 API table that scripts/setup-poly-win32meta.sh generates from Microsoft's win32metadata
# (build/poly-win32meta/nfcpoly_win32_meta.c, declared by lib/poly/nfcpoly_win32_meta.h) against MinGW-w64's headers and import
# libraries, an independent description of the same API (hand-written, and older):
#   build    the table compiles with gcc, x86_64-w64-mingw32-gcc and i686-w64-mingw32-gcc (-c: it is data)
#   table    a host program linked with it reads it back: sorted by strcmp, parameter ranges, flags, the version
#   consts   every constant, x86_64: _Static_assert((long long)(NAME) == value) after the MinGW headers below (UNICODE defined,
#            as the metadata gives the W value for the neutral names: LVM_GETITEM). A name the headers do not declare, or that
#            is not an integer constant expression there (a GUID, a string, a typedef), is skipped; a value that differs only
#            above bit 31 (0xC0000005 as an unsigned 32-bit vs -1073741819) is counted as equal as a 32-bit word
#   fns      every x64 function the headers declare, by C++ templates in static_asserts on &NAME (x86_64-w64-mingw32-g++;
#            GCC's "the comparison reduces to" note gives MinGW's side): the parameter count, and the class and size of each
#            parameter and of the result (integer of N bytes and its signedness, pointer, char/wchar_t pointer, float, struct)
#   x86      every x86 function the headers declare (i686-w64-mingw32-g++): __stdcall or __cdecl (or variadic) and the bytes of
#            the arguments (each rounded up to 4), against the table's flags and parameter types
#   imports  every function against MinGW's import libraries: x86_64 __imp_NAME in lib<dll>.a (or in another one); i686
#            __imp__NAME@N (stdcall, N the bytes of the arguments) or __imp__NAME (cdecl). MinGW's .def files have wrong
#            decorations in places: a difference that the i686 headers settle in the table's favour is counted as MinGW's
#   link     the declared functions of the common system DLLs: a program taking &NAME of each links against
#            -lkernel32 -luser32 -lgdi32 -ladvapi32 -lshell32 -lole32 -loleaut32 -lws2_32 -lcomctl32 -lcomdlg32 -lshlwapi
# The script fails on a difference it cannot explain: every mismatch of a value, a count, a type class or size, a calling
# convention or argument size is either in a category explained below (KNOWN, KNOWN_CONST_RULES) or fails the check. Differences
# in signedness only (DWORD vs INT), enum vs integer of the same size and void* vs char* are counted and listed, not failed.
#   WIN32META_C=FILE      check FILE instead of build/poly-win32meta/nfcpoly_win32_meta.c
#   WIN32META_VERBOSE=1   list every difference, not the first ones per category
#   WIN32META_OUT=DIR     keep the probes and the lists of differences in DIR
# Prints a SKIP line and exits 0 when the generated file, MinGW-w64 (x86_64 and i686 gcc, g++, nm) or ruby are missing.
cd "$(dirname "$0")/../.."
gen=${WIN32META_C:-build/poly-win32meta/nfcpoly_win32_meta.c}
[ -f "$gen" ] || { echo "SKIP poly win32meta: $gen not found (scripts/setup-poly-win32meta.sh generates it)"; exit 0; }
for t in x86_64-w64-mingw32-gcc x86_64-w64-mingw32-g++ x86_64-w64-mingw32-nm i686-w64-mingw32-gcc i686-w64-mingw32-g++ i686-w64-mingw32-nm gcc ruby; do
  command -v $t >/dev/null || { echo "SKIP poly win32meta: $t not found (apt-get install g++-mingw-w64-x86-64 g++-mingw-w64-i686)"; exit 0; }
done
exec ruby -x "$0" "$gen"
#!ruby
require "tmpdir"
require "open3"
require "etc"
require "fileutils"

GEN = ARGV[0]
VERBOSE = !ENV["WIN32META_VERBOSE"].to_s.empty?
JOBS = [Etc.nprocessors, 8].min
TYPES = %w[VOID I8 U8 I16 U16 I32 U32 I64 U64 ISIZE USIZE PTR PSTR PWSTR BOOL BOOLEAN F32 F64 STRUCT OTHER].freeze
$fail = false
class ProbeVoid < StandardError; end
Thread.report_on_exception = false

def ok(msg) = puts("ok   poly win32meta #{msg}")

def bad(msg)
  puts "FAIL poly win32meta #{msg}"
  $fail = true
end

def sh(*argv)
  out, st = Open3.capture2e(*argv)
  [out, st.success?]
end

# runs the block over items, JOBS at a time; results in item order
def parallel(items)
  q = Queue.new
  items.each_with_index { |it, i| q << [it, i] }
  q.close
  res = Array.new(items.size)
  Array.new(JOBS) { Thread.new { while (x = q.pop) do res[x[1]] = yield(x[0]) end } }.each(&:join)
  res
end

def show(list, n = 8)
  (VERBOSE ? list : list.first(n)).each { |l| puts "       #{l}" }
  puts "       ... (#{list.size - n} more; WIN32META_VERBOSE=1 lists them)" if !VERBOSE && list.size > n
end

# The MinGW headers the probes include after windows.h: the headers of MinGW-w64's include directory (WinRT's windows.*.h
# aside) that compile after windows.h on their own and all together, in C (x86_64) and C++ (x86_64 and i686), found once by
# adding them one by one (the common ones first) and dropping each that broke the set. d2d1.h is last: in C it #undefs
# DECLARE_INTERFACE, which breaks the COM headers after it. Left out, as they conflict with headers kept: dshow.h, mfapi.h and
# mfidl.h (ksmedia.h/strmif.h), endpointvolume.h (ntsecapi.h), wininet.h (winhttp.h), bh.h and netmon.h; and multimon.h and
# mapinls.h, which #define GetSystemMetrics, lstrlenW, ... to stubs of their own.
HEADERS = %w[
  winsock2.h ws2tcpip.h mswsock.h windns.h iphlpapi.h winhttp.h winternl.h ntsecapi.h ntstatus.h shlobj.h shlwapi.h shellapi.h
  shellscalingapi.h commctrl.h commdlg.h richedit.h imm.h uxtheme.h dwmapi.h vssym32.h objbase.h oleauto.h olectl.h propsys.h
  propvarutil.h wincodec.h d3d9.h d3d11.h d3d12.h dxgi1_6.h dwrite.h dsound.h mmdeviceapi.h audioclient.h dbghelp.h psapi.h
  tlhelp32.h setupapi.h cfgmgr32.h winioctl.h wincrypt.h ncrypt.h bcrypt.h wintrust.h softpub.h sddl.h aclapi.h lm.h wtsapi32.h
  userenv.h winsvc.h evntrace.h evntprov.h tdh.h pdh.h msi.h msiquery.h winspool.h winhvplatform.h winhvemulation.h http.h
  wlanapi.h netfw.h taskschd.h wbemidl.h virtdisk.h dbt.h hidsdi.h bluetoothapis.h sensorsapi.h powrprof.h xinput.h dinput.h
  wincred.h credssp.h schannel.h winevt.h ktmw32.h _bsd_types.h _mingw.h _mingw_dxhelper.h _mingw_mac.h _mingw_off_t.h
  _mingw_secapi.h _mingw_stdarg.h _mingw_unicode.h _timeval.h accctrl.h aclui.h activation.h activaut.h activecf.h activeds.h
  activprof.h activscp.h adc.h adhoc.h admex.h adodef.h adoguids.h adoid.h adptif.h adsdb.h adserr.h adsiid.h adsnms.h
  adsprop.h adssts.h adtgen.h advpub.h af_irda.h afxres.h agtctl.h agterr.h agtsvr.h alg.h amaudio.h apdevpkey.h apiset.h
  apisetcconv.h appmgmt.h appmodel.h aqadmtyp.h asptlb.h assert.h asyncinfo.h atacct.h atalkwsh.h atsmedia.h audevcod.h
  audioapotypes.h audioendpoints.h audiopolicy.h audiosessiontypes.h austream.h authif.h authz.h aux_ulib.h avifmt.h aviriff.h
  avrfsdk.h avrt.h axextendenums.h azroles.h basetsd.h basetyps.h batclass.h bdamedia.h bdatypes.h bemapiset.h bidispl.h bits.h
  bits1_5.h bits2_0.h bits2_5.h bits3_0.h bits5_0.h bitscfg.h bitsmsg.h blberr.h bthdef.h bthsdpdef.h bugcodes.h callobj.h
  cardmod.h casetup.h cchannel.h cderr.h cdoexerr.h cdoexstr.h cdonts.h cdosyserr.h cdosysstr.h celib.h certadm.h certbase.h
  certbcli.h certcli.h certenc.h certexit.h certif.h certmod.h certpol.h certreqd.h certsrv.h certview.h cfg.h cguid.h
  chanmgr.h cierror.h clfs.h cluscfgguids.h cluscfgserver.h cluscfgwizard.h cmdtree.h cmnquery.h codecapi.h colordlg.h
  comadmin.h combaseapi.h comcat.h comdefsp.h comlite.h commapi.h complex.h compobj.h compressapi.h compstui.h computecore.h
  computedefs.h computenetwork.h computestorage.h comsvcs.h comutil.h concurrencysal.h conio.h control.h cor.h corecrt.h
  corecrt_startup.h corecrt_stdio_config.h corecrt_wstdlib.h corerror.h corhdr.h cpl.h cplext.h credentialprovider.h crtdbg.h
  crtdefs.h cryptuiapi.h cscapi.h cscobj.h ctfutb.h ctxtcall.h ctype.h custcntl.h d2d1_1.h d2d1effectauthor.h d2d1effects.h
  d2dbasetypes.h d2derr.h d3d10.h d3d10_1.h d3d10effect.h d3d10misc.h d3d10sdklayers.h d3d11_1.h d3d11_2.h d3d11_3.h d3d11_4.h
  d3d11on12.h d3d11sdklayers.h d3d12sdklayers.h d3d12shader.h d3d9types.h d3dcommon.h datapath.h datetimeapi.h davclnt.h
  dbdaoerr.h dbdaoid.h dbgautoattach.h dbgprop.h dciddi.h dciman.h dcommon.h dcompanimation.h dcomptypes.h dde.h ddeml.h
  debugapi.h delayimp.h devguid.h devioctl.h devpkey.h devpropdef.h dhcpcsdk.h dhcpssdk.h dhtmldid.h dhtmliid.h digitalv.h
  dimm.h dir.h direct.h directmanipulation.h dirent.h diskguid.h dismapi.h dispatch.h dispex.h dlcapi.h dlgs.h dls1.h dls2.h
  dmdls.h dmerror.h dmksctrl.h dmodshow.h dmusbuff.h docobj.h docobjectservice.h documenttarget.h domdid.h dos.h downloadmgr.h
  dpapi.h dpfilter.h driverspecs.h dsconf.h dsgetdc.h dsquery.h dsrole.h dssec.h dtchelp.h dvdevcod.h dvobj.h dwrite_1.h
  dwrite_2.h dwrite_3.h dxerr8.h dxerr9.h dxgi.h dxgi1_2.h dxgi1_3.h dxgi1_4.h dxgi1_5.h dxgicommon.h dxgidebug.h dxgiformat.h
  dxgitype.h dxva.h eapauthenticatoractiondefine.h eapauthenticatortypes.h eaphosterror.h eapmethodtypes.h eaptypes.h
  edevdefs.h ehstorapi.h elscore.h elssrvc.h emptyvc.h errhandlingapi.h errno.h error.h errorrep.h errors.h evcode.h eventsys.h
  eventtoken.h evntcons.h exchform.h excpt.h exdisp.h exdispid.h expandedresources.h fci.h fcntl.h fdi.h fenv.h fibersapi.h
  fileapi.h fileextd.h filter.h filterr.h float.h fltdefs.h fltwinerror.h fontsub.h fpieee.h fsrmenums.h fsrmerr.h ftsiface.h
  ftw.h functiondiscoverycategories.h functiondiscoveryconstraints.h functiondiscoverykeys.h functiondiscoverykeys_devpkey.h
  fusion.h fwpmtypes.h fwpmu.h fwptypes.h gb18030.h gdiplus.h getopt.h gpio.h gpmgmt.h guiddef.h handleapi.h heapapi.h
  hidclass.h hidusage.h highlevelmonitorconfigurationapi.h hlguids.h hliface.h hlink.h hostinfo.h hstring.h htiface.h
  htiframe.h htmlguid.h htmlhelp.h httpext.h httpfilt.h httprequestid.h i_cryptasn1tls.h ia64reg.h iaccess.h iadmext.h iadmw.h
  iads.h icftypes.h icm.h icodecapi.h identitycommon.h idf.h idispids.h iedial.h ieeefp.h ieverp.h ifdef.h iiis.h iiscnfg.h
  iisrsta.h iketypes.h ime.h in6addr.h inaddr.h indexsrv.h inetreg.h inetsdk.h infstr.h initoid.h inputscope.h inspectable.h
  interlockedapi.h intrin.h intsafe.h io.h ioapiset.h ioevent.h ioringapi.h ipexport.h ipifcons.h ipinfoid.h ipmib.h iprtrmib.h
  ipsectypes.h iptypes.h ipxconst.h ipxrip.h ipxrtdef.h ipxsap.h ipxtfflt.h isguids.h issper16.h issperr.h isysmon.h
  ivectorchangedeventargs.h iwamreg.h jobapi.h joystickapi.h knownfolders.h ks.h ksdebug.h ksmedia.h ktmtypes.h kxia64.h
  l2cmn.h libgen.h libloaderapi.h libloaderapi2.h limits.h lmcons.h lmerr.h lmon.h lmserver.h lmshare.h lmsname.h lmstats.h
  lmuse.h lmuseflg.h lmwksta.h loadperf.h locale.h locationapi.h lowlevelmonitorconfigurationapi.h lpmapi.h lzexpand.h
  madcapcl.h magnification.h malloc.h manipulations.h mapi.h mapicode.h mapidbg.h mapiguid.h mapioid.h mapitags.h
  mapiwin.h math.h mbstring.h mciapi.h mciavi.h mcx.h mdcommsg.h mddefw.h mdmsg.h mediaerr.h mem.h memory.h memoryapi.h
  mergemod.h mferror.h mfmp2dlna.h mgmtapi.h mi.h midles.h mimedisp.h mimeinfo.h minappmodel.h minmax.h minwinbase.h
  minwindef.h mlang.h mmcobj.h mmddk.h mmeapi.h mmiscapi.h mmiscapi2.h mmreg.h mmstream.h mmsyscom.h mmsystem.h mobsync.h
  moniker.h mpeg2bits.h mpeg2data.h mpeg2psiparser.h mpeg2structs.h mprapi.h mprerror.h mq.h mqmail.h msacmdlg.h mscat.h
  msclus.h mscoree.h msctf.h msctfmonitorapi.h msdadc.h msdaguid.h msdaipp.h msdaipper.h msdaosp.h msdasc.h msdatsrc.h msdrm.h
  msdrmdefs.h msdshape.h msfs.h mshtmcid.h mshtmdid.h mshtmhst.h mshtml.h mshtmlc.h msidefs.h msimcntl.h msimcsdk.h msinkaut.h
  msoledbsql.h msopc.h mspab.h msplog.h mspst.h msremote.h mssip.h msstkppg.h mstask.h msterr.h msxml.h msxml2.h msxml2did.h
  msxml6did.h msxmldid.h mtsadmin.h mtsevents.h mtsgrp.h mtx.h mtxadmin.h mtxattr.h mtxdm.h muiload.h multinfo.h
  namedpipeapi.h namespaceapi.h napcertrelyingparty.h napcommon.h napenforcementclient.h napmanagement.h
  napmicrosoftvendorids.h napprotocol.h napservermanagement.h napsystemhealthagent.h napsystemhealthvalidator.h naptypes.h
  naputil.h nb30.h ndkinfo.h ndr64types.h ndrtypes.h netcfgn.h netcfgx.h netcon.h neterr.h netevent.h netlistmgr.h netprov.h
  nettypes.h new.h newapis.h newdev.h nldef.h npapi.h nsemail.h nserror.h nspapi.h ntdd1394.h ntddbeep.h ntddcdrm.h ntddcdvd.h
  ntdddisk.h ntddft.h ntddkbd.h ntddmmc.h ntddmodm.h ntddmou.h ntddndis.h ntddpar.h ntddpsch.h ntddscsi.h ntddstor.h ntddtdi.h
  ntddvdeo.h ntdef.h ntdsapi.h ntdsbcli.h ntdsbmsg.h ntiologc.h ntioring_x.h ntldap.h ntmsapi.h ntmsmli.h ntquery.h ntsdexts.h
  ntverp.h nvme.h oaidl.h objectarray.h objerror.h objidl.h objidlbase.h objsafe.h ocidl.h ocmm.h odbcinst.h ole2.h ole2ver.h
  oleacc.h olectlid.h oledb.h oledbdep.h oledberr.h oleidl.h oletx2xa.h optary.h packoff.h packon.h patchapi.h patchwiz.h
  pathcch.h pbt.h pchannel.h pciprop.h pcrt32.h pdhmsg.h penwin.h perflib.h perhist.h persist.h pgobootrun.h
  physicalmonitorenumerationapi.h pla.h playsoundapi.h pnrpdef.h poclass.h polarity.h poppack.h portabledevicetypes.h
  powerbase.h powersetting.h prntvpt.h process.h processenv.h processthreadsapi.h processtopologyapi.h profile.h profileapi.h
  profinfo.h proofofpossessioncookieinfo.h propidl.h propkey.h propkeydef.h prsht.h pshpack1.h pshpack2.h pshpack4.h pshpack8.h
  pshpck16.h pstore.h pthread.h pthread_compat.h pthread_signal.h pthread_time.h pthread_unistd.h qmgr.h qos.h qospol.h ras.h
  rasdlg.h raseapif.h raserror.h rasshost.h rdpencomapi.h realtimeapiset.h reason.h recguids.h regbag.h regstr.h
  restartmanager.h rkeysvcc.h rnderr.h roapi.h robuffer.h rpc.h rpcasync.h rpcdce.h rpcdcep.h rpcndr.h rpcnsi.h rpcnsip.h
  rpcnterr.h rpcsal.h rpcssl.h rrascfg.h rtcapi.h rtccore.h rtcerr.h rtinfo.h rtm.h rtmv2.h rtutils.h sal.h sapi.h sas.h
  scarderr.h scesvc.h sched.h schedule.h schnlsp.h scode.h scrnsave.h scrptids.h sdkddkver.h sdpblb.h sdperr.h search.h
  securityappcontainer.h securitybaseapi.h sehmap.h semaphore.h sens.h sensapi.h sensevts.h sensors.h servprov.h setjmp.h
  setjmpex.h sfc.h shappmgr.h share.h shcore.h shdeprecated.h shdispid.h sherrors.h shfolder.h shldisp.h shlguid.h shobjidl.h
  shtypes.h signal.h simpdata.h simpdc.h sipbase.h sisbkup.h slerror.h slpublic.h smpab.h smpms.h smpxp.h smtpguid.h smx.h
  snmp.h spatialaudioclient.h spatialaudiometadata.h specstrings.h spellcheck.h sperror.h sql.h sqlext.h sqltypes.h sqlucode.h
  srrestoreptapi.h srv.h sspguid.h sspserr.h stdarg.h stddef.h stdexcpt.h stdint.h stdio.h stdlib.h stierr.h stireg.h stllock.h
  stm.h storage.h storduid.h storprop.h stralign.h string.h stringapiset.h strings.h strsafe.h structuredquerycondition.h
  subsmgr.h svcguid.h synchapi.h sysinfoapi.h syslimits.h systemmediatransportcontrolsinterop.h systemtopologyapi.h t2embapi.h
  tabflicks.h tapi.h tapi3err.h tbs.h tcerror.h tcguid.h tcpestats.h tdiinfo.h textstor.h threadpoolapiset.h
  threadpoollegacyapiset.h thumbcache.h time.h timeapi.h timeprov.h timezoneapi.h tlbref.h tlogstg.h tom.h tpcshrd.h transact.h
  triedcid.h triediid.h triedit.h tsattrs.h tspi.h tsvirtualchannels.h tvout.h txcoord.h txctx.h txdtc.h txfw32.h uastrfnc.h
  uchar.h uianimation.h uiautomation.h uiautomationclient.h uiautomationcore.h uiviewsettingsinterop.h umx.h unistd.h unknwn.h
  unknwnbase.h urlhist.h urlmon.h usb.h usb100.h usb200.h usbdi.h usbioctl.h usbiodef.h usbprint.h usbscan.h usbspec.h usp10.h
  utilapiset.h utime.h uuids.h vadefs.h vcr.h vdmdbg.h vdslun.h versionhelpers.h vfwmsgs.h vsadmin.h vsanimation.h vsbackup.h
  vsmgmt.h vsprov.h vss.h vsserror.h vsstyle.h vswriter.h w32api.h wabcode.h wabnot.h wabtags.h wbemads.h wbemcli.h wbemdisp.h
  wbemprov.h wbemtran.h wchar.h wcmconfig.h wct.h wctype.h wdsbp.h wdsclientapi.h wdstptmgmt.h webauthn.h wfext.h wia.h
  wiavideo.h winable.h winapifamily.h winbase.h wincodecsdk.h wincon.h winddiui.h windef.h windot11.h windows.h
  windowscontracts.h windowsx.h winefs.h winerror.h wingdi.h winhvplatformdefs.h winldap.h winnetwk.h winnls.h winnls32.h
  winnt.h winperf.h winreg.h winres.h winresrc.h winsafer.h winsatcominterfacei.h winscard.h winsdkver.h winsmcrd.h winsnmp.h
  winsock.h winsplp.h winstring.h winusb.h winusbio.h winuser.h winver.h winwlx.h wlanihvtypes.h wlantypes.h wmistr.h
  wmiutils.h wmp.h wmpids.h wmpservices.h wmsbuffer.h wmsecure.h wnnc.h wow64apiset.h wownt16.h wownt32.h wpapi.h wpapimsg.h
  wpcapi.h wpcevent.h wpcrsmsg.h wpftpmsg.h wppstmsg.h wpspihlp.h wptypes.h wpwizmsg.h ws2bth.h ws2def.h ws2dnet.h ws2spi.h
  wsdxml.h wsdxmldom.h wshisotp.h wsipv6ok.h wsipx.h wslapi.h wsmandisp.h wsnetbs.h wsnwlink.h wspiapi.h wsrm.h wsvns.h
  wtypes.h wtypesbase.h wuapi.h wuerror.h xa.h xapo.h xapofx.h xaudio2.h xaudio2fx.h xcmc.h xcmcext.h xcmcmsxt.h xenroll.h
  xlocinfo.h xmath.h xmldomdid.h xmldsodid.h xmllite.h xmltrnsf.h xolehlp.h xpsdigitalsignature.h xpsobjectmodel.h
  xpsobjectmodel_1.h xpsprint.h xpsrassvc.h ymath.h yvals.h zmouse.h d2d1.h
].freeze
PRE = "#define _WIN32_WINNT 0x0A00\n#define NTDDI_VERSION 0x0A00000C\n#define UNICODE\n#define _UNICODE\n#include <windows.h>\n" +
      HEADERS.map { |h| "#include <#{h}>\n" }.join

# Explained differences, by name. Each was looked at in MinGW-w64's headers and .def files and in the metadata; the reasons are
# judgements from those two sources and Microsoft's documentation, not a comparison with the Windows SDK's own headers.
KNOWN_REASONS = {
  sdk_config: "a build setting of the SDK the metadata was scraped with (WINVER, NTDDI_VERSION, ...), not an API constant",
  compiler_specific: "an intrinsic hint whose value belongs to the compiler (MSVC's _MM_HINT_*, GCC's xmmintrin.h has others)",
  version_variant: "MinGW's header picks another variant of the value: an older _WIN32_WINNT branch (QS_INPUT, SM_CMETRICS), the 16-bit or Winsock 1 definition (SEC_E_* in issper16.h, SOMAXCONN), ANSI vs Unicode ODBC (SQL_UNICODE*)",
  severity_bits: "a message-table or status code: MinGW and the metadata differ in the severity/customer/facility bits of the same code",
  enum_order: "an enumerator whose value is its position: the SDK added or removed members before it, or MinGW's transcription of the enum is off",
  renumbered: "a DISPID renumbered between MSHTML/Windows Media versions; MinGW has the older numbers",
  newer_sdk: "the metadata follows a newer SDK than MinGW: an end-of-range, count or mask value that grew, or a value or signature that changed",
  large_integer: "LARGE_INTEGER/ULARGE_INTEGER by value: the metadata declares a 64-bit integer, MinGW the union (same ABI on x64 and x86)",
  pointer_struct: "PACKAGE_INFO_REFERENCE is a pointer typedef in the SDK, a one-pointer struct by value in MinGW (same ABI on x64 and x86)",
  mingw_header: "MinGW's header declares the function differently from the documented prototype the metadata follows (missing WINAPI, a DWORD for a PDWORD or UINT64, WINBOOL for BOOLEAN)",
  mingw_def: "MinGW's import library (.def) decorates the function wrongly on i686: @4 or @0 placeholders, a wrong byte count, no decoration for a stdcall function, or @N for a __cdecl or variadic one",
}.freeze
KNOWN_GROUPS = {
  const: {
    sdk_config: %w[
      API_VERSION_NUMBER COR_VERSION_MINOR CSVER_MAJOR CSVER_MINOR DIRECTSOUND_VERSION HSE_VERSION_MAJOR LOAD_TLB_AS_32BIT
      LOAD_TLB_AS_64BIT MICROSOFT_WINDOWS_WINBASE_H_DEFINE_INTERLOCKED_CPLUSPLUS_OVERLOADS NDIS_SUPPORT_NDIS6 NDIS_SUPPORT_NDIS61
      NDIS_SUPPORT_NDIS620 NDIS_SUPPORT_NDIS630 NTDDI_VERSION ODBCVER PRAGMA_DEPRECATED_DDK RPC_CALL_ATTRIBUTES_VERSION
      SQL_SPEC_MINOR STGOPTIONS_VERSION TAPI_CURRENT_VERSION WDK_NTDDI_VERSION WEBAUTHN_API_CURRENT_VERSION
      WEBAUTHN_ASSERTION_CURRENT_VERSION WEBAUTHN_AUTHENTICATOR_GET_ASSERTION_OPTIONS_CURRENT_VERSION
      WEBAUTHN_AUTHENTICATOR_MAKE_CREDENTIAL_OPTIONS_CURRENT_VERSION WEBAUTHN_CREDENTIAL_ATTESTATION_CURRENT_VERSION WIN32
      WINCODEC_SDK_VERSION WINVER _WIN32_MSI
    ],
    compiler_specific: %w[
      PF_TEMPORAL_LEVEL_1 PF_TEMPORAL_LEVEL_3 _MM_HINT_T0 _MM_HINT_T2
    ],
    version_variant: %w[
      MCN_GETDAYSTATE PM_QS_INPUT PROTECTION_LEVEL_DEFAULT PSH_WIZARD97 QS_ALLEVENTS QS_ALLINPUT QS_INPUT RPC_X_INVALID_BOUND
      RPC_X_INVALID_BUFFER RPC_X_INVALID_TAG RPC_X_NO_MEMORY RPC_X_PIPE_APP_MEMORY RPC_X_SS_CONTEXT_MISMATCH SEC_E_BAD_PKGID
      SEC_E_CANNOT_INSTALL SEC_E_CANNOT_PACK SEC_E_CONTEXT_EXPIRED SEC_E_INCOMPLETE_MESSAGE SEC_E_INSUFFICIENT_MEMORY
      SEC_E_INTERNAL_ERROR SEC_E_INVALID_HANDLE SEC_E_INVALID_TOKEN SEC_E_LOGON_DENIED SEC_E_MESSAGE_ALTERED SEC_E_NOT_OWNER
      SEC_E_NOT_SUPPORTED SEC_E_NO_AUTHENTICATING_AUTHORITY SEC_E_NO_CREDENTIALS SEC_E_NO_IMPERSONATION SEC_E_NO_SPM
      SEC_E_OUT_OF_SEQUENCE SEC_E_QOP_NOT_SUPPORTED SEC_E_SECPKG_NOT_FOUND SEC_E_TARGET_UNKNOWN SEC_E_UNKNOWN_CREDENTIALS
      SEC_E_UNSUPPORTED_FUNCTION SEC_I_COMPLETE_AND_CONTINUE SEC_I_COMPLETE_NEEDED SEC_I_CONTINUE_NEEDED SEC_I_LOCAL_LOGON
      SM_CMETRICS SOMAXCONN SQL_C_INTERVAL_DAY SQL_C_INTERVAL_DAY_TO_HOUR SQL_C_INTERVAL_DAY_TO_MINUTE
      SQL_C_INTERVAL_DAY_TO_SECOND SQL_C_INTERVAL_HOUR SQL_C_INTERVAL_HOUR_TO_MINUTE SQL_C_INTERVAL_HOUR_TO_SECOND
      SQL_C_INTERVAL_MINUTE SQL_C_INTERVAL_MINUTE_TO_SECOND SQL_C_INTERVAL_MONTH SQL_C_INTERVAL_SECOND SQL_C_INTERVAL_YEAR
      SQL_C_INTERVAL_YEAR_TO_MONTH SQL_INTERVAL_DAY SQL_INTERVAL_DAY_TO_HOUR SQL_INTERVAL_DAY_TO_MINUTE SQL_INTERVAL_DAY_TO_SECOND
      SQL_INTERVAL_HOUR SQL_INTERVAL_HOUR_TO_MINUTE SQL_INTERVAL_HOUR_TO_SECOND SQL_INTERVAL_MINUTE SQL_INTERVAL_MINUTE_TO_SECOND
      SQL_INTERVAL_MONTH SQL_INTERVAL_SECOND SQL_INTERVAL_YEAR SQL_INTERVAL_YEAR_TO_MONTH SQL_UNICODE SQL_UNICODE_CHAR
      SQL_UNICODE_LONGVARCHAR SQL_UNICODE_VARCHAR WM_MOUSELAST
    ],
    severity_bits: %w[
      BOOTING_IN_SAFEMODE_DSREPAIR BOOTING_IN_SAFEMODE_MINIMAL BOOTING_IN_SAFEMODE_NETWORK BOOTLOG_ENABLED BUGCODE_ID_DRIVER
      EAP_E_CERT_STORE_INACCESSIBLE EAP_E_EAPHOST_METHOD_INVALID_PACKET EAP_E_EAPHOST_REMOTE_INVALID_PACKET
      EAP_E_EAPHOST_XML_MALFORMED EAP_E_METHOD_CONFIG_DOES_NOT_SUPPORT_SSO EAP_E_USER_CREDENTIALS_REJECTED
      EAP_E_USER_NAME_PASSWORD_REJECTED EAP_I_EAPHOST_FIRST EVENT_NBT_CREATE_DEVICE E_NOTFOUND IMPERSONATING_WORKER_THREAD
      STATUS_GRAPHICS_DRIVER_MISMATCH STATUS_PKU2U_CERT_FAILURE mtsErrCoReqCompInstalled
    ],
    enum_order: %w[
      CARD_PADDING_NONE CARD_PADDING_PKCS1 CONNECTION_LAN CONNECTION_WAN ClfsClientRecord D3D11_FENCE_FLAG_NONE
      DI_FLAGSEX_RESERVED2 DI_FLAGSEX_RESERVED3 DRM_MSG_ACQUIRE_ADVISORY DRM_MSG_ACQUIRE_CLIENTLICENSOR
      DRM_MSG_ACQUIRE_ISSUANCE_LICENSE_TEMPLATE DRM_MSG_SIGN_ISSUANCE_LICENSE DWRITE_FONT_PROPERTY_ID_FAMILY_NAME
      DWRITE_FONT_PROPERTY_ID_PREFERRED_FAMILY_NAME DitherTypeDualSpiral4x4 DitherTypeDualSpiral8x8 DitherTypeErrorDiffusion
      DitherTypeSpiral4x4 DitherTypeSpiral8x8 EmfPlusRecordTotal EmfPlusRecordTypeBeginContainer
      EmfPlusRecordTypeBeginContainerNoParams EmfPlusRecordTypeDrawDriverString EmfPlusRecordTypeEndContainer
      EmfPlusRecordTypeMultiplyWorldTransform EmfPlusRecordTypeOffsetClip EmfPlusRecordTypeResetClip
      EmfPlusRecordTypeResetWorldTransform EmfPlusRecordTypeRestore EmfPlusRecordTypeRotateWorldTransform EmfPlusRecordTypeSave
      EmfPlusRecordTypeScaleWorldTransform EmfPlusRecordTypeSerializableObject EmfPlusRecordTypeSetClipPath
      EmfPlusRecordTypeSetClipRect EmfPlusRecordTypeSetClipRegion EmfPlusRecordTypeSetCompositingMode
      EmfPlusRecordTypeSetCompositingQuality EmfPlusRecordTypeSetInterpolationMode EmfPlusRecordTypeSetPageTransform
      EmfPlusRecordTypeSetPixelOffsetMode EmfPlusRecordTypeSetTSClip EmfPlusRecordTypeSetTSGraphics
      EmfPlusRecordTypeSetWorldTransform EmfPlusRecordTypeStrokeFillPath EmfPlusRecordTypeTranslateWorldTransform
      FileCaseSensitiveInfo FileNormalizedNameInfo IME_MODE_SBCSCHAR INTERNET_SCHEME_FTP INTERNET_SCHEME_HTTP
      INTERNET_SCHEME_HTTPS INTERNET_SCHEME_SOCKS MDMSPKR_CALLSETUP MDMSPKR_DIAL MDMSPKR_OFF MDMSPKR_ON ObjectTypeCustomLineCap
      ObjectTypeFont ObjectTypeGraphics ObjectTypeImageAttributes ObjectTypeStringFormat PRINTER_OPTION_CACHE
      PRINTER_OPTION_CLIENT_CHANGE PRINTER_OPTION_NO_CACHE QC_CONTAINS RPC_CALL_STATUS_CANCELLED RPC_CALL_STATUS_DISCONNECTED
      WLOOP_TYPE_RELEASE dphDownloading dphInitializing dphVerifying kJobConsumption kJobProduction styleColumnSpanNotSet
      styleColumnSpanOne styleTransformStyleNotSet tomAlignInterLetter tomAlignScaled
    ],
    renumbered: %w[
      DISPID_A_ACCEVENTRECORDID_END DISPID_A_ACCEVENTRECORDID_START DISPID_A_MEDIAASPECTRATIO DISPID_A_MEDIACOLOR
      DISPID_A_MEDIACOLORINDEX DISPID_A_MEDIADEVICEASPECTRATIO DISPID_A_MEDIADEVICEHEIGHT DISPID_A_MEDIADEVICEWIDTH
      DISPID_A_MEDIAGRID DISPID_A_MEDIAHEIGHT DISPID_A_MEDIAMAXASPECTRATIO DISPID_A_MEDIAMAXCOLOR DISPID_A_MEDIAMAXCOLORINDEX
      DISPID_A_MEDIAMAXDEVICEASPECTRATIO DISPID_A_MEDIAMAXDEVICEHEIGHT DISPID_A_MEDIAMAXDEVICEWIDTH DISPID_A_MEDIAMAXHEIGHT
      DISPID_A_MEDIAMAXMONOCHROME DISPID_A_MEDIAMAXRESOLUTION DISPID_A_MEDIAMAXWIDTH DISPID_A_MEDIAMINASPECTRATIO
      DISPID_A_MEDIAMINCOLOR DISPID_A_MEDIAMINCOLORINDEX DISPID_A_MEDIAMINDEVICEASPECTRATIO DISPID_A_MEDIAMINDEVICEHEIGHT
      DISPID_A_MEDIAMINDEVICEWIDTH DISPID_A_MEDIAMINHEIGHT DISPID_A_MEDIAMINMONOCHROME DISPID_A_MEDIAMINRESOLUTION
      DISPID_A_MEDIAMINWIDTH DISPID_A_MEDIAMONOCHROME DISPID_A_MEDIAMSHIGHCONTRAST DISPID_A_MEDIAMSVIEWSTATE
      DISPID_A_MEDIAORIENTATION DISPID_A_MEDIARESOLUTION DISPID_A_MEDIASCAN DISPID_A_MEDIAWIDTH DISPID_DOM_ERROR2
      DISPID_DOM_ERROR2_ALLERRORS DISPID_DOM_ERROR2_ERRORPARAMETERS DISPID_DOM_ERROR2_ERRORPARAMETERSCOUNT
      DISPID_DOM_ERROR2_ERRORXPATH DISPID_DOM_ERROR2__TOP DISPID_DOM_ERRORCOLLECTION DISPID_DOM_ERRORCOLLECTION_LENGTH
      DISPID_DOM_ERRORCOLLECTION_NEXT DISPID_DOM_ERRORCOLLECTION_RESET DISPID_DOM_ERRORCOLLECTION__TOP
      DISPID_IHTMLSELECTELEMENT_MULTIPLE DISPID_IHTMLSELECTELEMENT_OPTIONS DISPID_IHTMLSELECTELEMENT_SELECTEDINDEX
      DISPID_IHTMLSELECTELEMENT_SIZE DISPID_IHTMLSELECTELEMENT_TYPE DISPID_IHTMLSELECTELEMENT_VALUE DISPID_INTERNAL_ARIAATOMIC
      DISPID_INTERNAL_ARIAAUTOCOMPLETE DISPID_INTERNAL_ARIADROPEFFECT DISPID_INTERNAL_ARIAGRABBED DISPID_INTERNAL_ARIALABEL
      DISPID_INTERNAL_ARIAMULTILINE DISPID_INTERNAL_ARIAORIENTATION DISPID_INTERNAL_ARIASORT DISPID_INTERNAL_ARIAVALUETEXT
      DISPID_INTERNAL_A_MS_HYPHENATE_LIMIT_AFTER DISPID_INTERNAL_A_MS_HYPHENATE_LIMIT_BEFORE
      DISPID_INTERNAL_A_MS_HYPHENATE_LIMIT_WORDS DISPID_INTERNAL_BACKGROUNDDEFINITION DISPID_INTERNAL_CATTRIBUTEPTRCACHE
      DISPID_INTERNAL_FIRST DISPID_INTERNAL_FONTFACEUNICODERANGE DISPID_INTERNAL_NAMEDFLOWCOLLECTION
      DISPID_INTERNAL_PAGEFLOWCOLLECTION DISPID_INTERNAL_REQUIRED DISPID_INTERNAL_TOUCHTARGETHANDLER DISPID_SELECT
      DISPID_SHELLUIHELPERLAST DISPID_XMLDOM_DOCUMENT2 DISPID_XMLDOM_DOCUMENT2_GETPROPERTY DISPID_XMLDOM_DOCUMENT2_NAMESPACES
      DISPID_XMLDOM_DOCUMENT2_SCHEMAS DISPID_XMLDOM_DOCUMENT2_SETPROPERTY DISPID_XMLDOM_DOCUMENT2_VALIDATE
      DISPID_XMLDOM_DOCUMENT2__TOP DISPID_XMLDOM_DOCUMENT3 DISPID_XMLDOM_DOCUMENT3_IMPORTNODE DISPID_XMLDOM_DOCUMENT3_VALIDATENODE
      DISPID_XMLDOM_DOCUMENT3__TOP DISPID_XMLDOM_SELECTION DISPID_XMLDOM_SELECTION_CLONE DISPID_XMLDOM_SELECTION_CONTEXT
      DISPID_XMLDOM_SELECTION_EXPR DISPID_XMLDOM_SELECTION_GETPROPERTY DISPID_XMLDOM_SELECTION_MATCHES
      DISPID_XMLDOM_SELECTION_PEEKNODE DISPID_XMLDOM_SELECTION_REMOVEALL DISPID_XMLDOM_SELECTION_REMOVENEXT
      DISPID_XMLDOM_SELECTION_SETPROPERTY DISPID_XMLDOM_SELECTION__TOP
    ],
    newer_sdk: %w[
      CERT_FIRST_RESERVED_PROP_ID CM_DISABLE_BITS CM_GETIDLIST_FILTER_BITS CM_REMOVE_BITS CM_SETUP_BITS COD_SERVICE_MASK
      CREDUI_MAX_MESSAGE_LENGTH CRED_MAX_CREDENTIAL_BLOB_SIZE CRYPTNET_PRE_FETCH_SCAN_AFTER_TRIGGER_DELAY_SECONDS_DEFAULT
      CSTORAGEPROPERTY D3D11_MESSAGE_ID_D3D11_1_MESSAGES_END D3D11_MESSAGE_ID_D3D11_MESSAGES_END DBSESSIONCOUNTDEFAULT
      DEVPROP_TRUE DIIDFLAG_BITS DIIRFLAG_BITS DIIRFLAG_SYSTEM_BITS DNS_ADDRESS_STRING_LENGTH DNS_MAX_IP4_REVERSE_NAME_LENGTH
      DNS_MAX_IP6_REVERSE_NAME_LENGTH DNS_MAX_REVERSE_NAME_LENGTH DRIVER_UNTRUSTED_RANK DRIVER_W9X_SUSPECT_RANK DS_PING_FLAGS
      ForestTrustRecordTypeLast IP4_ADDRESS_STRING_LENGTH IP6_ADDRESS_STRING_BUFFER_LENGTH IP6_ADDRESS_STRING_LENGTH
      JOY_HW_LASTENTRY LAP_GIAC_VALUE MAX_IF_TYPE MAX_PROPSHEETUI_REASON_INDEX MQ_MAX_MSG_LABEL_LEN MSV1_0_MAX_NTLM3_LIFE
      MiniDumpValidTypeFlags PID_SECURITY PSM_BNEP PolicyLastEntry RASBASEEND ROUTEBASEEND SECPKG_ATTR_SUBJECT_SECURITY_ATTRIBUTES
      SPQ_FLAG_VALID SYNCMGRHANDLERFLAG_MASK SYNCMGRITEM_ITEMFLAGMASK TCP_INITIAL_RTO_NO_SYN_RETRANSMISSIONS
      TCP_INITIAL_RTO_UNSPECIFIED_MAX_SYN_RETRANSMISSIONS TRUST_ATTRIBUTES_VALID WEBAUTHN_CTAP_TRANSPORT_FLAGS_MASK WIA_NUM_DIP
      WIA_NUM_IPC WiaItemTypeMask XAUDIO2_DEFAULT_PROCESSOR XAUDIO2_MAX_SAMPLE_RATE _XmlWriterProperty_Last eapPropReserved
      miUserMask ofReserved wlan_notification_acm_end
    ],
  },
  fn: {
    newer_sdk: %w[SpoolerFindFirstPrinterChangeNotification PathQuoteSpacesA PathQuoteSpacesW PathUnquoteSpacesA PathUnquoteSpacesW],
    large_integer: %w[CoRevokeInitializeSpy SetFilePointerEx WinUsb_GetAdjustedFrameNumber],
    pointer_struct: %w[ClosePackageInfo GetPackageApplicationIds GetPackageInfo GetPackageInfo2],
    mingw_header: %w[IPsecSaContextUpdate0 K32GetWsChangesEx LsnEqual LsnGreater LsnLess LsnNull],
  },
  x86: {
    mingw_header: %w[BackupPerfRegistryToFileW RestorePerfRegistryFromFileW WslConfigureDistribution WslGetDistributionConfiguration
                     WslIsDistributionRegistered WslLaunch WslLaunchInteractive WslRegisterDistribution WslUnregisterDistribution],
  },
  import: {
    mingw_def: %w[
      BrowseForGPO DhcpEnumClasses SLActivateProduct SLConsumeRight SLDepositOfflineConfirmationId SLFireEvent
      SLGenerateOfflineInstallationId SLGetInstalledProductKeyIds SLGetLicense SLGetLicenseFileId SLGetLicensingStatusInformation
      SLGetPKeyId SLGetSLIDList SLGetServerStatus SLInstallLicense SLInstallProofOfPurchase SLRegisterEvent SLSetCurrentProductKey
      SLUninstallLicense SLUninstallProofOfPurchase SLUnregisterEvent ClearPersistentIScsiDevices SetupPersistentIScsiDevices
      SetupPersistentIScsiVolumes GetTnefStreamCodepage OpenStreamOnFile OpenTnefStream OpenTnefStreamEx RTFSync
      WrapCompressedRTFStream HSTRING_UserFree64 HSTRING_UserMarshal64 HSTRING_UserSize64 HSTRING_UserUnmarshal64
      WerUnregisterAppLocalDump AuthzInitializeObjectAccessAuditEvent AuthzInitializeObjectAccessAuditEvent2
      AuthzReportSecurityEvent RtlRestoreContext SetupWriteTextLog SetupWriteTextLogError
    ],
  },
}.freeze
KNOWN = KNOWN_GROUPS.each_with_object({}) { |(kind, g), h| g.each { |why, names| names.each { |n| h[[kind, n]] = why } } }.freeze
# end-of-range markers and masks that grow with each SDK: explained as :newer_sdk when the value differs
KNOWN_CONST_RULES = [
  [/(?:\A|_)(?:MAX|MAXIMUM|LAST|COUNT|ALL|VALID_FLAGS|VALID_MASK|MASK_ALL|MASK_VALID|CURR_MAX)(?:_[A-Z]+)?\z|Max[A-Z]?\w*\z|\AMax|Maximum\z|ClassMax\z/, :newer_sdk],
].freeze

def known(name, kind)
  return KNOWN[[kind, name]] if KNOWN[[kind, name]]
  return nil unless kind == :const
  KNOWN_CONST_RULES.each { |re, why| return why if name.match?(re) }
  nil
end

out_dir = ENV["WIN32META_OUT"].to_s
tmp = out_dir.empty? ? Dir.mktmpdir("win32meta") : (FileUtils.mkdir_p(out_dir); out_dir)
at_exit { FileUtils.rm_rf(tmp) if out_dir.empty? }

# ---- build
[%w[gcc], %w[x86_64-w64-mingw32-gcc], %w[i686-w64-mingw32-gcc]].each do |cc|
  out, good = sh(*cc, "-std=c99", "-pedantic", "-Wall", "-Wextra", "-Werror", "-O0", "-I", "lib/poly", "-c", GEN, "-o", "#{tmp}/t.o")
  good ? ok("build #{cc[0]} -c") : (bad("build #{cc[0]} -c"); puts out.lines.first(20).join)
end

# ---- table: read it back through the header
File.write("#{tmp}/dump.c", <<~C)
  #include <stdio.h>
  #include <string.h>
  #include "nfcpoly_win32_meta.h"
  int main(void) {
    unsigned i, j, nparams = 0;
    int bad = 0;
    printf("V %s\\n", nfcpoly_w32_version);
    for (i = 0; i < nfcpoly_w32_nconsts; i++) {
      if (i && strcmp(nfcpoly_w32_consts[i - 1].name, nfcpoly_w32_consts[i].name) >= 0) { printf("E const order %s\\n", nfcpoly_w32_consts[i].name); bad = 1; }
      printf("C %s %lld\\n", nfcpoly_w32_consts[i].name, nfcpoly_w32_consts[i].value);
    }
    for (i = 0; i < nfcpoly_w32_nfns; i++) {
      const struct nfcpoly_w32_fn* f = &nfcpoly_w32_fns[i];
      if (i && strcmp(nfcpoly_w32_fns[i - 1].name, f->name) > 0) { printf("E fn order %s\\n", f->name); bad = 1; }
      if (i && strcmp(nfcpoly_w32_fns[i - 1].name, f->name) == 0 && (nfcpoly_w32_fns[i - 1].flags & f->flags & 0x70)) { printf("E fn arch overlap %s\\n", f->name); bad = 1; }
      if (!(f->flags & 0x70) || (f->flags & ~0x73u) || f->ret > NFCPOLY_W32_OTHER || f->params != nparams) { printf("E fn fields %s\\n", f->name); bad = 1; }
      for (j = 0; j < f->nparams; j++) if (nfcpoly_w32_params[f->params + j] > NFCPOLY_W32_OTHER) { printf("E fn param %s\\n", f->name); bad = 1; }
      printf("F %s %s %u %u %u", f->name, f->dll, f->nparams, f->ret, f->flags);
      for (j = 0; j < f->nparams; j++) printf(" %u", nfcpoly_w32_params[f->params + j]);
      printf("\\n");
      nparams = f->params + f->nparams;
    }
    return bad;
  }
C
out, good = sh("gcc", "-O1", "-I", "lib/poly", "#{tmp}/dump.c", GEN, "-o", "#{tmp}/dump")
unless good
  bad("table (the dump program does not build)")
  puts out.lines.first(20).join
  exit 1
end
out, good = sh("#{tmp}/dump")
consts = []
fns = []
version = nil
out.each_line do |l|
  t, *r = l.split
  case t
  when "V" then version = r[0]
  when "C" then consts << [r[0], Integer(r[1])]
  when "F" then fns << { name: r[0], dll: r[1], np: r[2].to_i, ret: TYPES[r[3].to_i], flags: r[4].to_i, params: r[5..].map { |x| TYPES[x.to_i] } }
  end
end
if good && version && !consts.empty? && !fns.empty?
  ok("table: #{version}, #{consts.size} constants, #{fns.size} functions, #{fns.sum { |f| f[:np] }} parameters")
else
  bad("table")
  puts out.lines.grep(/\AE /).first(20).join
end

# ---- the MinGW side
File.write("#{tmp}/pre.h", PRE)
out, good = sh("x86_64-w64-mingw32-gcc", "-E", "-dM", "-x", "c", "#{tmp}/pre.h")
unless good
  bad("the MinGW headers do not preprocess")
  puts out.lines.first(20).join
  exit 1
end
macros = {}
out.each_line { |l| macros[$1] = true if l =~ /\A#define ([A-Za-z_][A-Za-z0-9_]*)[ (]/ || l =~ /\A#define ([A-Za-z_][A-Za-z0-9_]*)$/ }
# The identifiers of the preprocessed headers: a name that is neither a macro nor one of these is not declared and is not
# compiled (GCC's spelling suggestions for undeclared names would make the probes very slow).
idents = lambda do |cc, lang|
  out, good = sh(cc, *(lang == "c++" ? ["-std=gnu++17"] : []), "-E", "-P", "-x", lang, "#{tmp}/pre.h")
  unless good
    bad("the MinGW headers do not preprocess as #{lang} (#{cc})")
    exit 1
  end
  out.scan(/[A-Za-z_][A-Za-z0-9_]*/).to_h { |w| [w, true] }
end
# The functions the headers declare, from GCC's -aux-info (the prototypes of a C translation unit): only these are probed (a
# name C++ cannot find costs GCC a spelling-suggestion search over all the headers' names, minutes for thousands of names).
declared_fns = lambda do |cc|
  out, good = sh(cc, "-fsyntax-only", "-w", "-aux-info", "#{tmp}/aux-#{cc}.txt", "-x", "c", "#{tmp}/pre.h")
  unless good
    bad("the MinGW headers do not compile (#{cc})")
    exit 1
  end
  File.read("#{tmp}/aux-#{cc}.txt").scan(/\*\/ .*?\b([A-Za-z_]\w*) \(/).flatten.to_h { |n| [n, true] }
end
# diagnostics of a probe by line: { line => [[kind, text]] }
diag = lambda do |file, out|
  res = Hash.new { |h, k| h[k] = [] }
  base = Regexp.escape(File.basename(file))
  in_probe = false
  pre_lines = PRE.lines.size
  out.each_line do |l|
    if l =~ /\A(?:.*\/)?#{base}:(\d+):(?:\d+:)? (error|note|warning): (.*)/
      res[$1.to_i] << [$2, $3.strip]
      in_probe ||= $1.to_i > pre_lines
    elsif l =~ /: (?:fatal )?error: / && !in_probe
      res[:elsewhere] << ["error", l.strip] # an error in a header before any probe line: the probe is void
    end
  end
  res
end
# compiles one probe per batch, JOBS at a time: the block gives the lines of a batch item; result: per item, the diagnostics of
# each of its lines
probe = lambda do |items, prefix, ext, cc_argv, &lines_of|
  begin
    slices = items.each_slice([(items.size + JOBS * 2 - 1) / (JOBS * 2), 1].max).to_a
    parallel(slices.each_with_index.to_a) do |slice, bi|
      file = "#{tmp}/#{prefix}#{bi}.#{ext}"
      text = +""
      spans = []
      line = (ext == "c" ? PRE : CXXPRE).lines.size
      slice.each do |it|
        ls = lines_of.call(it)
        spans << [line + 1, ls.size]
        line += ls.size
        ls.each { |l| text << l << "\n" }
      end
      # a last line that must fail: a probe whose diagnostics do not reach it did not run
      canary = ext == "c" ? "_Static_assert(0, \"CANARY\");" : "static_assert(0, \"CANARY\");"
      File.write(file, (ext == "c" ? PRE : CXXPRE) + text + canary + "\n")
      out, = sh(*cc_argv, "-fsyntax-only", "-w", "-fmax-errors=0", "-fno-diagnostics-show-caret", "-ftrack-macro-expansion=0", file)
      d = diag.call(file, out)
      early = d.select { |ln, _| ln.is_a?(Integer) && ln <= PRE.lines.size }.values.flatten(1)
      if d[line + 1].none? { |_, t| t.include?("CANARY") } || !d[:elsewhere].empty? || early.any? { |k, _| k == "error" }
        raise ProbeVoid, "probe #{file}: #{cc_argv[0]} did not check it (errors in the headers, or it stopped early)\n" +
                         (d[:elsewhere] + early).first(10).map { |_, t| "       #{t}\n" }.join
      end
      slice.zip(spans).map { |it, (first, n)| [it, Array.new(n) { |k| d[first + k] }] }
    end.flatten(1)
  rescue ProbeVoid => e
    bad(e.message)
    exit 1
  end
end
reduces = ->(msgs) { msgs.map { |_, m| m[/the comparison reduces to '\((-?\d+) == /, 1] }.compact.first&.to_i }
other_errors = ->(msgs) { msgs.select { |k, t| k == "error" && !t.start_with?("static assertion failed") } }

CXXPRE = PRE + <<~'CXX'
  #include <type_traits>
  namespace w32chk {
  template<class wT> constexpr int tc() {
    if constexpr (std::is_void<wT>::value) return 0;
    else if constexpr (std::is_enum<wT>::value) return 200 + (int)sizeof(wT) * 10;
    else if constexpr (std::is_integral<wT>::value) return 100 + (int)sizeof(wT) * 10 + (std::is_signed<wT>::value ? 1 : 0);
    else if constexpr (std::is_floating_point<wT>::value) return 300 + (int)sizeof(wT) * 10;
    else if constexpr (std::is_pointer<wT>::value) {
      typedef typename std::remove_cv<typename std::remove_pointer<wT>::type>::type wP;
      if constexpr (std::is_same<wP, char>::value || std::is_same<wP, signed char>::value || std::is_same<wP, unsigned char>::value) return 401;
      else if constexpr (std::is_same<wP, wchar_t>::value || std::is_same<wP, unsigned short>::value || std::is_same<wP, short>::value) return 402;
      else return 400;
    }
    else if constexpr (std::is_reference<wT>::value) return 400; // REFIID and the like in C++: a pointer
    else if constexpr (std::is_class<wT>::value || std::is_union<wT>::value) return 500;
    else return 900;
  }
  template<int wI, class... wA> struct nth;
  template<class wH, class... wA> struct nth<0, wH, wA...> { typedef wH type; };
  template<int wI, class wH, class... wA> struct nth<wI, wH, wA...> { typedef typename nth<wI - 1, wA...>::type type; };
  template<int wI> struct at {
    template<class wR, class... wA> static constexpr int f(wR (*)(wA...)) { return tc<typename nth<wI, wR, wA...>::type>(); }
    template<class wR, class... wA> static constexpr int f(wR (*)(wA..., ...)) { return tc<typename nth<wI, wR, wA...>::type>(); }
  };
  template<class wR, class... wA> constexpr int np(wR (*)(wA...)) { return sizeof...(wA); }
  template<class wR, class... wA> constexpr int np(wR (*)(wA..., ...)) { return 1000 + sizeof...(wA); }
  #ifndef _WIN64
  template<class wT> constexpr int asz() { return std::is_reference<wT>::value ? 4 : ((int)sizeof(wT) + 3) / 4 * 4; }
  template<class... wA> constexpr int ab() { return (0 + ... + asz<wA>()); }
  template<class wR, class... wA> constexpr int cc(wR (__stdcall*)(wA...)) { return 100000 + ab<wA...>(); }
  template<class wR, class... wA> constexpr int cc(wR (__cdecl*)(wA...)) { return 200000 + ab<wA...>(); }
  template<class wR, class... wA> constexpr int cc(wR (__cdecl*)(wA..., ...)) { return 300000 + ab<wA...>(); }
  #endif
  }
CXX

# ---- consts
cids = idents.call("x86_64-w64-mingw32-gcc", "c")
cres = Hash.new { |h, k| h[k] = [] }
cres[:undeclared] = consts.reject { |n, _| macros[n] || cids[n] }
lit = ->(v) { v == -(1 << 63) ? "(-9223372036854775807LL-1)" : "(#{v}LL)" }
probe.call(consts.select { |n, _| macros[n] || cids[n] }, "c", "c", ["x86_64-w64-mingw32-gcc"]) do |n, v|
  ["_Static_assert((long long)(#{n}) == #{lit.(v)}, \"E\");", "_Static_assert((unsigned)(#{n}) == (unsigned)#{lit.(v)}, \"L\");"]
end.each do |(n, v), (e, lo)|
  other = other_errors.(e + lo)
  kind = if other.any? { |_, t| t.include?("undeclared") } then :undeclared
         elsif !other.empty? then :not_integer_constant
         elsif e.empty? then :equal
         elsif lo.empty? then :equal_low32
         else :mismatch
         end
  cres[kind] << [n, v]
end
checked = cres[:equal].size + cres[:equal_low32].size + cres[:mismatch].size
nmacro = (cres[:equal] + cres[:equal_low32] + cres[:mismatch]).count { |n, _| macros[n] }
puts "     consts: #{consts.size}: checked #{checked} (#{nmacro} macros, #{checked - nmacro} enumerators or constants): " \
     "equal #{cres[:equal].size}, equal as 32-bit words #{cres[:equal_low32].size}, different #{cres[:mismatch].size}; " \
     "skipped #{cres[:undeclared].size} not declared by MinGW, #{cres[:not_integer_constant].size} not an integer constant there"
# MinGW's values of the differing names, for the listing: each as an initialized variable, read back from the assembly
mingw_val = {}
unless cres[:mismatch].empty?
  File.write("#{tmp}/values.c", PRE + cres[:mismatch].each_with_index.map { |(n, _), i| "long long w32v_#{i} = (long long)(#{n});\n" }.join)
  sh("x86_64-w64-mingw32-gcc", "-w", "-O0", "-S", "#{tmp}/values.c", "-o", "#{tmp}/values.s")
  asm = File.exist?("#{tmp}/values.s") ? File.read("#{tmp}/values.s") : ""
  asm.scan(/^w32v_(\d+):\s*\n\s*\.(quad\s+-?\d+|zero\s+8)/) { |i, v| mingw_val[cres[:mismatch][i.to_i][0]] = v.start_with?("zero") ? 0 : v[/-?\d+/].to_i }
end
cdesc = ->(n, v) { "#{n}: #{v} in the table, #{mingw_val[n] || "?"} in MinGW" }
File.write("#{tmp}/consts-different.txt", cres[:mismatch].map { |n, v| "#{cdesc.(n, v)} #{known(n, :const)}\n" }.join)
explained = cres[:mismatch].group_by { |n, _| known(n, :const) }
unexplained = explained.delete(nil) || []
explained.sort_by { |k, _| k.to_s }.each { |k, l| puts "     consts explained (#{l.size}): #{KNOWN_REASONS.fetch(k)}"; show(l.map { |n, v| cdesc.(n, v) }, 4) }
if unexplained.empty?
  ok("consts (#{cres[:mismatch].size} differences, all explained)")
else
  bad("consts: #{unexplained.size} unexplained differences (the table's value; WIN32META_OUT keeps consts-different.txt)")
  show(unexplained.map { |n, v| cdesc.(n, v) }, 30)
end

# ---- fns: the prototypes of the x64 functions
EXPECT = { "VOID" => 0, "I8" => 111, "U8" => 110, "I16" => 121, "U16" => 120, "I32" => 141, "U32" => 140, "I64" => 181,
           "U64" => 180, "ISIZE" => 181, "USIZE" => 180, "PTR" => 400, "PSTR" => 401, "PWSTR" => 402, "BOOL" => 141,
           "BOOLEAN" => 110, "F32" => 340, "F64" => 380, "STRUCT" => 500 }.freeze
cname = lambda do |c|
  { 0 => "void", 400 => "pointer", 401 => "char pointer", 402 => "wchar_t pointer", 500 => "struct", 900 => "other" }[c] ||
    "#{%w[? int enum float][c / 100]}#{(c % 100) / 10 * 8}#{c / 100 == 1 ? (c.odd? ? "s" : "u") : ""}"
end
x64 = fns.select { |f| f[:flags] & 0x20 != 0 }
xids = declared_fns.call("x86_64-w64-mingw32-gcc")
fres = Hash.new { |h, k| h[k] = [] }
declared = {}
x64.each { |f| fres[macros[f[:name]] ? :macro : :undeclared] << [f, nil] if macros[f[:name]] || !xids[f[:name]] }
probe.call(x64.select { |f| xids[f[:name]] && !macros[f[:name]] }, "f", "cpp", %w[x86_64-w64-mingw32-g++ -std=gnu++17]) do |f|
  n = f[:name]
  ["static_assert(w32chk::np(&#{n}) == #{f[:np]}, \"N\");"] +
    ([f[:ret]] + f[:params]).each_with_index.map do |t, i|
      e = EXPECT[t] || 999
      e == 400 ? "static_assert(w32chk::at<#{i}>::f(&#{n}) / 10 == 40, \"P\");" : "static_assert(w32chk::at<#{i}>::f(&#{n}) == #{e}, \"T\");"
    end
end.each do |f, (count, *types)|
  oth = other_errors.(count)
  if oth.any? { |_, m| m.include?("was not declared") }
    fres[:undeclared] << [f, nil]
    next
  elsif !oth.empty?
    fres[:not_a_function] << [f, "#{f[:name]}: #{oth.first[1]}"]
    next
  end
  declared[f[:name]] = true
  fres[:declared] << [f, nil]
  got = reduces.(count)
  if got && got == 1000 + f[:np]
    fres[:vararg_in_mingw] << [f, nil]
  elsif got
    fres[:count_mismatch] << [f, "#{f[:name]} (#{f[:dll]}): #{f[:np]} parameters in the table, #{got % 1000}#{got >= 1000 ? " and ..." : ""} in MinGW"]
    next
  end
  ([f[:ret]] + f[:params]).each_with_index do |t, i|
    msgs = types[i]
    if other_errors.(msgs).empty? && msgs.none? { |k, _| k == "error" }
      fres[:type_equal] << [f, nil]
      next
    end
    got = reduces.(msgs)
    got *= 10 if got && EXPECT[t] == 400 # the pointer test compares code / 10
    e = EXPECT[t] || 999
    detail = "#{f[:name]} #{i == 0 ? "result" : "parameter #{i}"}: #{t} in the table, #{got ? cname.(got) : msgs.first[1]} in MinGW"
    kind = if got.nil? then :type_error
           elsif got / 100 == 1 && e / 100 == 1 && got / 10 == e / 10 then :type_sign
           elsif got / 100 == 2 && e / 100 == 1 && got / 10 % 10 == e / 10 % 10 then :type_enum
           elsif got / 10 == 40 && e / 10 == 40 then :type_text_pointer
           elsif got / 10 == 40 && %w[ISIZE USIZE].include?(t) then :type_intptr_pointer
           elsif t == "PTR" && [181, 180].include?(got) then :type_intptr_pointer
           else :type_mismatch
           end
    fres[kind] << [f, detail]
  end
end
ntypes = %i[type_equal type_sign type_enum type_text_pointer type_intptr_pointer type_mismatch type_error].sum { |k| fres[k].size }
puts "     fns: #{x64.size} x64 functions: declared by MinGW #{fres[:declared].size}; skipped #{fres[:undeclared].size} not declared, " \
     "#{fres[:not_a_function].size} not one function in C++ (overloaded), #{fres[:macro].size} a macro in MinGW; parameter count equal " \
     "#{fres[:declared].size - fres[:count_mismatch].size} (#{fres[:vararg_in_mingw].size} variadic in MinGW), different #{fres[:count_mismatch].size}"
puts "     fns: #{ntypes} parameter and result types compared: equal #{fres[:type_equal].size}; other signedness " \
     "#{fres[:type_sign].size}, an enum of the same size in MinGW #{fres[:type_enum].size}, pointer vs char/wchar_t pointer " \
     "#{fres[:type_text_pointer].size}, pointer-sized integer vs pointer #{fres[:type_intptr_pointer].size} (none of these matters for " \
     "a call through machine words); different #{fres[:type_mismatch].size}, not comparable #{fres[:type_error].size}"
%i[type_sign type_enum type_text_pointer type_intptr_pointer not_a_function].each do |k|
  next if fres[k].empty?
  puts "     fns #{k} (#{fres[k].size}):"
  show(fres[k].map(&:last), VERBOSE ? 0 : 4)
end
File.write("#{tmp}/fns-different.txt", fres.flat_map { |k, l| l.map { |f, d| "#{k} #{f[:name]} #{d}\n" } }.join)
diffs = fres[:count_mismatch] + fres[:type_mismatch] + fres[:type_error]
explained = diffs.group_by { |f, _| known(f[:name], :fn) }
unexplained = explained.delete(nil) || []
explained.sort_by { |k, _| k.to_s }.each { |k, l| puts "     fns explained (#{l.size}): #{KNOWN_REASONS.fetch(k)}"; show(l.map(&:last), 4) }
if unexplained.empty?
  ok("fns (#{diffs.size} differences in count, class or size, all explained)")
else
  bad("fns: #{unexplained.size} unexplained differences in count, class or size")
  show(unexplained.map(&:last), 30)
end

# ---- MinGW's import libraries: the __imp_ symbols of every lib*.a, x86_64 and i686
imps = {}
%w[x86_64 i686].each do |arch|
  dir = "/usr/#{arch}-w64-mingw32/lib"
  unless File.directory?(dir)
    libgcc = sh("#{arch}-w64-mingw32-gcc", "-print-file-name=libkernel32.a")[0].strip
    dir = File.dirname(libgcc)
  end
  libs = Dir["#{dir}/lib*.a"].sort
  syms = {}
  parallel(libs.each_slice(40).to_a) do |group|
    out, = sh("#{arch}-w64-mingw32-nm", "-A", "-g", *group)
    out.each_line.filter_map { |l| [$1.downcase, $2] if l =~ %r{/lib([^/:]+)\.a:[^:]*: *[0-9a-f]* I (__imp_\S+)} }
  end.each { |l| l.each { |lib, sym| (syms[sym] ||= []) << lib } }
  imps[arch] = [syms, libs.to_h { |l| [File.basename(l, ".a").sub(/\Alib/, "").downcase, true] }]
end
stdcall = {} # NAME => __imp__NAME@N of i686
imps["i686"][0].each_key { |sym| stdcall[$1] ||= sym if sym =~ /\A__imp__(.+)@\d+\z/ }
# the convention and argument bytes MinGW's i686 import library gives a function: [1 (stdcall) or 2 (cdecl), bytes], or nil
lib_conv = lambda do |name|
  if imps["i686"][0]["__imp__#{name}"] then [2, nil]
  elsif (d = stdcall[name]) then [1, d[/@(\d+)\z/, 1].to_i]
  end
end

# ---- x86: calling convention and argument bytes from the i686 headers
x86 = fns.select { |f| f[:flags] & 0x10 != 0 }
iids = declared_fns.call("i686-w64-mingw32-gcc")
abytes = ->(f) { f[:params].any? { |t| t == "STRUCT" || t == "OTHER" } ? nil : f[:params].sum { |t| %w[I64 U64 F64].include?(t) ? 8 : 4 } }
xres = Hash.new { |h, k| h[k] = [] }
x86_header = {} # name => [cdecl?, bytes] from MinGW's i686 headers
probe.call(x86.select { |f| iids[f[:name]] && !macros[f[:name]] }, "x", "cpp", %w[i686-w64-mingw32-g++ -std=gnu++17]) do |f|
  ["static_assert(w32chk::cc(&#{f[:name]}) == 0, \"C\");"]
end.each do |f, (msgs)|
  got = reduces.(msgs)
  unless got
    xres[other_errors.(msgs).any? { |_, m| m.include?("was not declared") } ? :undeclared : :not_comparable] << [f, nil]
    next
  end
  x86_header[f[:name]] = [got / 100000, got % 100000]
  conv = f[:flags] & 0x02 != 0 ? [2, 3] : [1]
  bytes = abytes.(f)
  lc = lib_conv.(f[:name])
  lib_agrees = lc && lc[0] == (f[:flags] & 2 != 0 ? 2 : 1) && (lc[0] == 2 || bytes.nil? || lc[1] == bytes)
  if !conv.include?(got / 100000)
    xres[lib_agrees ? :header_wrong : :conv_mismatch] <<
      [f, "#{f[:name]} (#{f[:dll]}): #{f[:flags] & 2 != 0 ? "cdecl" : "stdcall"} in the table, " \
          "#{%w[? stdcall cdecl cdecl-variadic][got / 100000]} in MinGW's header#{lib_agrees ? " (MinGW's import library agrees with the table)" : ""}"]
  elsif bytes.nil?
    xres[:struct_by_value] << [f, nil]
  elsif got / 100000 == 3 || bytes == got % 100000
    xres[:equal] << [f, nil]
  else
    xres[lib_agrees ? :header_wrong : :bytes_mismatch] <<
      [f, "#{f[:name]} (#{f[:dll]}): #{bytes} argument bytes in the table, #{got % 100000} in MinGW's header" \
          "#{lib_agrees ? " (MinGW's import library agrees with the table)" : ""}"]
  end
end
puts "     x86: #{x86.size} x86 functions: declared by MinGW #{x86_header.size}: convention and argument bytes equal " \
     "#{xres[:equal].size}, struct by value (convention only) #{xres[:struct_by_value].size}, other convention " \
     "#{xres[:conv_mismatch].size}, other bytes #{xres[:bytes_mismatch].size}, other convention or bytes where MinGW's own import " \
     "library agrees with the table #{xres[:header_wrong].size}; skipped #{x86.size - x86_header.size} not declared or not one function"
unless xres[:header_wrong].empty?
  puts "     x86 header_wrong (#{xres[:header_wrong].size}): MinGW's header lacks WINAPI (or has other types) where its import library agrees with the table:"
  show(xres[:header_wrong].map(&:last), VERBOSE ? 0 : 4)
end
diffs = xres[:conv_mismatch] + xres[:bytes_mismatch]
explained = diffs.group_by { |f, _| known(f[:name], :x86) }
unexplained = explained.delete(nil) || []
explained.sort_by { |k, _| k.to_s }.each { |k, l| puts "     x86 explained (#{l.size}): #{KNOWN_REASONS.fetch(k)}"; show(l.map(&:last), 4) }
if unexplained.empty?
  ok("x86 (#{diffs.size} differences, all explained)")
else
  bad("x86: #{unexplained.size} unexplained differences")
  show(unexplained.map(&:last), 30)
end

# ---- imports: MinGW's import libraries
ires = Hash.new { |h, k| h[k] = [] }
fns.each do |f|
  lib = f[:dll].downcase.sub(/\.(dll|drv|exe|cpl|ocx|sys)\z/, "")
  if f[:flags] & 0x20 != 0
    syms, have = imps["x86_64"]
    where = syms["__imp_#{f[:name]}"]
    k = if where&.include?(lib) then :x64_ok
        elsif where then :x64_other_lib
        elsif have[lib] then :x64_missing
        else :x64_no_lib
        end
    ires[k] << [f, "#{f[:name]} (#{f[:dll]})#{where ? " in lib#{where.uniq.first(3).join(".a, lib")}.a" : ""}"]
  end
  next unless f[:flags] & 0x10 != 0
  syms, = imps["i686"]
  bytes = abytes.(f)
  deco = syms["__imp__#{f[:name]}"] ? nil : stdcall[f[:name]]
  n = deco && deco[/@(\d+)\z/, 1].to_i
  k = if syms["__imp__#{f[:name]}"] then f[:flags] & 0x02 != 0 ? :x86_cdecl_ok : :x86_undecorated
      elsif !deco then :x86_missing
      elsif f[:flags] & 0x02 != 0 then :x86_stdcall_in_lib
      elsif bytes.nil? then :x86_stdcall_struct
      elsif n == bytes then :x86_stdcall_ok
      else :x86_stdcall_bytes
      end
  detail = "#{f[:name]} (#{f[:dll]}): #{f[:flags] & 2 != 0 ? "cdecl" : "stdcall #{bytes || "?"}"} in the table, " \
           "#{deco ? deco.sub("__imp__", "") : "undecorated"} in MinGW's import library"
  if %i[x86_undecorated x86_stdcall_in_lib x86_stdcall_bytes].include?(k)
    h = x86_header[f[:name]]
    if h && [h[0], 2].min == (f[:flags] & 2 != 0 ? 2 : 1) && (h[0] != 1 || bytes.nil? || h[1] == bytes)
      detail += " (MinGW's header agrees with the table)"
      k = :x86_lib_wrong
    end
  end
  ires[k] << [f, detail]
end
puts "     imports x86_64: #{fns.count { |f| f[:flags] & 0x20 != 0 }} functions: in lib<dll>.a #{ires[:x64_ok].size}, only in another " \
     "import library #{ires[:x64_other_lib].size} (api-ms-win-* sets in mincore or windowsapp, ...), not in lib<dll>.a #{ires[:x64_missing].size}, " \
     "no import library for the DLL #{ires[:x64_no_lib].size}"
puts "     imports i686: #{fns.count { |f| f[:flags] & 0x10 != 0 }} functions: stdcall with the table's argument bytes " \
     "#{ires[:x86_stdcall_ok].size}, stdcall with a struct by value #{ires[:x86_stdcall_struct].size}, cdecl #{ires[:x86_cdecl_ok].size}; " \
     "decorated differently, where MinGW's own header agrees with the table #{ires[:x86_lib_wrong].size}; " \
     "other bytes #{ires[:x86_stdcall_bytes].size}, stdcall in the table but undecorated #{ires[:x86_undecorated].size}, " \
     "cdecl in the table but decorated #{ires[:x86_stdcall_in_lib].size}; in no import library #{ires[:x86_missing].size}"
%i[x64_other_lib x86_lib_wrong].each do |k|
  next if ires[k].empty?
  puts "     imports #{k} (#{ires[k].size}):"
  show(ires[k].map(&:last), VERBOSE ? 0 : 4)
end
File.write("#{tmp}/imports.txt", ires.flat_map { |k, l| l.map { |_, d| "#{k} #{d}\n" } }.join)
diffs = ires[:x86_stdcall_bytes] + ires[:x86_undecorated] + ires[:x86_stdcall_in_lib]
explained = diffs.group_by { |f, _| known(f[:name], :import) }
unexplained = explained.delete(nil) || []
explained.sort_by { |k, _| k.to_s }.each { |k, l| puts "     imports explained (#{l.size}): #{KNOWN_REASONS.fetch(k)}"; show(l.map(&:last), 4) }
if unexplained.empty?
  ok("imports (#{diffs.size + ires[:x86_lib_wrong].size} i686 decoration differences, all explained)")
else
  bad("imports: #{unexplained.size} unexplained i686 decoration differences")
  show(unexplained.map(&:last), 30)
end

# ---- link: &NAME of the declared functions of common DLLs, linked against their import libraries
common = %w[kernel32 user32 gdi32 advapi32 shell32 ole32 oleaut32 ws2_32 comctl32 comdlg32 shlwapi]
in_lib = ires[:x64_ok].to_h { |f, _| [f[:name], true] }
candidates = x64.select { |f| declared[f[:name]] && common.include?(f[:dll].downcase.sub(/\.dll\z/, "")) }.uniq { |f| f[:name] }
sample, nolib = candidates.partition { |f| in_lib[f[:name]] }
unless nolib.empty?
  puts "     link: #{nolib.size} functions of these DLLs that MinGW's headers declare are not in its import libraries (MinGW's headers are newer than its .def files), not linked:"
  show(nolib.map { |f| f[:name] }, VERBOSE ? 0 : 4)
end
File.write("#{tmp}/link.cpp", CXXPRE + "void* const w32refs[] = {\n" + sample.map { |f| "(void*)&#{f[:name]},\n" }.join +
                              "nullptr};\nint main() { return w32refs[0] == nullptr; }\n")
out, good = sh("x86_64-w64-mingw32-g++", "-std=gnu++17", "-w", "-O0", "#{tmp}/link.cpp", "-o", "#{tmp}/link.exe", *common.map { |l| "-l#{l}" })
unresolved = out.scan(/undefined reference to `([^']+)'/).flatten.uniq.sort
if good
  ok("link: #{sample.size} functions of #{common.join(" ")} link")
elsif !unresolved.empty?
  bad("link: #{unresolved.size} of #{sample.size} functions do not link")
  show(unresolved, 30)
else
  bad("link")
  puts out.lines.grep(/error/).first(20).join
end
exit($fail ? 1 : 0)
