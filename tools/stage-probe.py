"""Build a disposable recovery init stopping after standard FirstStageMount.

Run from the built Android source root. Supply the three trusted Soong command
lines (compile first_stage_init.cpp, link recovery init, strip) and a new output
directory outside the source root. Original objects and libraries stay intact.
"""
from pathlib import Path
import os
import shlex
import subprocess
import sys

commands, out = map(lambda x: Path(x).resolve(), sys.argv[1:3])
trial = "--trial" in sys.argv[3:]
native_bpf = "--native-bpf" in sys.argv[3:]
if native_bpf and not trial:
    sys.exit("native BPF version detection is specific to the supervised trial")
compile_cmd, link_cmd, strip_cmd = map(shlex.split, commands.read_text().splitlines())
out.mkdir(parents=True,exist_ok=True)
init_src = Path('system/core/init/first_stage_init.cpp')
text = init_src.read_text()
marker = '    struct stat new_root_info{};'
assert text.count(marker)==1 and text.index('fsm->DoFirstStageMount()') < text.index(marker)
text = text.replace('#include <unistd.h>', '#include <unistd.h>\n#include <sys/reboot.h>')
text = text.replace('#include <sys/reboot.h>', '#include <sys/reboot.h>\n#include <sys/ioctl.h>\n#include <linux/fs.h>')
checkpoint = '''    if (!IsRecoveryMode()) {
        LOG(INFO) << "chopin first-stage mount completed";
        for (const char* file : {"/system/bin/init", "/vendor/etc", "/product", "/system_ext",
                                  "/dev/block/by-name/super", "/dev/kvm"}) {
            LOG(INFO) << "chopin stage " << file << " readable=" << (access(file,R_OK) == 0);
        }
    } else {
        LOG(ERROR) << "chopin unexpected recovery boot";
    }
    sync();
    reboot(RB_AUTOBOOT);
    LOG(FATAL) << "chopin stage probe reboot returned";
'''
if trial:
    checkpoint = checkpoint[:checkpoint.index("    sync();")] + r'''
    // Keep the known-good slot active across this supervised lab boot.
    // Only the misc partition is made read-only, until the next reset.
    std::string uevent, device;
    unsigned maj, min_num;
    const char* tmp = "/dev/chopin_trial_misc";
    bool ready =
        android::base::ReadFileToString("/sys/class/block/sdc1/uevent", &uevent) &&
        uevent.find("\nPARTNAME=misc\n") != std::string::npos &&
        android::base::ReadFileToString("/sys/class/block/sdc1/dev", &device) &&
        sscanf(device.c_str(), "%u:%u", &maj, &min_num) == 2 &&
        mknod(tmp, S_IFBLK | 0600, makedev(maj, min_num)) == 0;
    int trial_fd = ready ? open(tmp, O_RDONLY | O_CLOEXEC) : -1;
    int readonly = 1, verified = 0;
    if (trial_fd < 0 || ioctl(trial_fd, BLKROSET, &readonly) ||
        ioctl(trial_fd, BLKROGET, &verified) || verified != 1 ||
        cmdline.find("androidboot.slot_suffix=_a") == std::string::npos ||
        access("/sys/class/misc/kvm/dev",R_OK)) {
        PLOG(ERROR) << "chopin Android trial preflight failed";
        sync();
        reboot(RB_AUTOBOOT);
        LOG(FATAL) << "chopin trial reboot returned";
    }
    close(trial_fd);
    unlink(tmp);
    LOG(INFO) << "chopin Android trial preflight passed, misc is read-only";
'''
if native_bpf:
    checkpoint += r'''
    // The PixelOS 4.14 product profile assumes a 5.10 network stack.
    // Test the stock loader's uname path without rewriting either product image.
    const char* product = "/product/etc/build.prop";
    const char* shadow = "/mnt/chopin-trial-product.prop";
    const std::string legacy = "ro.bpf.kver_override=5.10.239\n";
    std::string properties;
    struct utsname kernel_info = {};
    CHECK(uname(&kernel_info) == 0 && strncmp(kernel_info.release, "6.18.", 5) == 0);
    CHECK(android::base::ReadFileToString(product, &properties));
    size_t pos = properties.find(legacy);
    CHECK(pos != std::string::npos && (pos == 0 || properties[pos-1] == '\n'));
    properties.erase(pos, legacy.size());
    CHECK(properties.find("ro.bpf.kver_override=") == std::string::npos);
    CHECK(android::base::WriteStringToFile(properties, shadow, 0600, 0, 0));
    CHECK(mount(shadow, product, nullptr, MS_BIND, nullptr) == 0);
    CHECK(mount(nullptr, product, nullptr, MS_BIND | MS_REMOUNT | MS_RDONLY |
                 MS_NOEXEC | MS_NOSUID | MS_NODEV, nullptr) == 0);
    LOG(INFO) << "chopin trial: network stack uses uname";
'''
if "--graphics" in sys.argv[3:]:
    if not (trial and native_bpf):
        sys.exit("Graphics profile needs --trial --native-bpf")
    text = text.replace("#include <linux/fs.h>", "#include <linux/fs.h>\n#include <linux/loop.h>")
    first = "    if (ForceNormalBoot(cmdline, bootconfig)) {"
    assert text.count(first)==1
    text = text.replace(first, '    int graphics_fd = open("/chopin-graphics.erofs", O_RDONLY | O_CLOEXEC);\n    CHECK(graphics_fd >= 0);\n'+first)
    # Softpipe compiles on demand. Avoid running the entire GPU shader
    # warmup workload on a single CPU before displaying the first frame.
    checkpoint = checkpoint.replace("properties.erase(pos, legacy.size());",
        'properties.replace(pos, legacy.size(), "service.sf.prime_shader_cache=false\\n");')
    if "--no-bootanimation" in sys.argv[3:]:
        checkpoint = checkpoint.replace("service.sf.prime_shader_cache=false",
                                        r"service.sf.prime_shader_cache=false\ndebug.sf.nobootanimation=1")
    checkpoint += (Path(__file__).resolve().parents[1]/"chopin"/"graphics-init.inc").read_text()
if "--awake-trial" in sys.argv[3:]:
    if not (trial and native_bpf and "--graphics" in sys.argv[3:]):
        sys.exit("Timed wake lock requires the supervised trial profile")
    # Only hold the CPU across the bounded run, including its watchdogd
    # deadline. Do not change the screen lock, charging or thermal rules.
    checkpoint += r'''
    int wake_fd = open("/sys/power/wake_lock", O_WRONLY | O_CLOEXEC);
    constexpr char wake[] = "chopin-lab 210000000000";
    bool held = wake_fd >= 0 &&
        TEMP_FAILURE_RETRY(write(wake_fd, wake, sizeof(wake) - 1)) == sizeof(wake) - 1;
    if (wake_fd >= 0) close(wake_fd);
    if (!held) {
        PLOG(ERROR) << "chopin: could not hold bounded trial wake lock";
        sync();
        reboot(RB_AUTOBOOT);
        LOG(FATAL) << "chopin trial reboot returned";
    }
    LOG(INFO) << "chopin: 210s trial wake lock acquired";
'''
if "--extended-trial" in sys.argv[3:]:
    if "--awake-trial" not in sys.argv[3:] or checkpoint.count('chopin-lab 210000000000') != 1:
        sys.exit("Extended supervision needs the timed trial wake lock")
    checkpoint = checkpoint.replace('chopin-lab 210000000000', 'chopin-lab 480000000000')
    checkpoint = checkpoint.replace('210s trial wake lock acquired', '480s trial wake lock acquired')
if "--vm-session" in sys.argv[3:]:
    if not trial or "--extended-trial" not in sys.argv[3:]:
        sys.exit("A VM host requires the supervised Android handoff")
    checkpoint += r'''
    if (access("/sys/firmware/chopin_session", R_OK | W_OK) ||
        access("/proc/device-tree/xiaomi,chopin-vm-session", F_OK)) {
        PLOG(ERROR) << "chopin: session monitor not available";
        sync();
        reboot(RB_AUTOBOOT);
        LOG(FATAL) << "chopin session reboot returned";
    }
'''
if "--native-recovery" in sys.argv[3:]:
    # Leave misc read-write so Android 17 vold MarkBootSuccessful, OTA, and Recovery work natively!
    checkpoint = checkpoint.replace('int readonly = 1, verified = 0;', 'int readonly = 0, verified = 0; (void)readonly; (void)verified;')
    checkpoint = checkpoint.replace('ioctl(trial_fd, BLKROSET, &readonly) ||\n        ioctl(trial_fd, BLKROGET, &verified) || verified != 1 ||', 'false ||')
    checkpoint = checkpoint.replace('misc is read-only', 'misc is read-write (native Recovery/OTA ready)')
    # Wrap entire Android normal-boot overlay block inside if (!IsRecoveryMode()) so Recovery (REC) boots cleanly!
    checkpoint = '    if (!IsRecoveryMode()) {\n' + checkpoint + '\n    } else {\n        LOG(INFO) << "chopin: native Recovery (REC) mode active on GKI 6.18";\n    }\n'
    text = text.replace(
        'int graphics_fd = open("/chopin-graphics.erofs", O_RDONLY | O_CLOEXEC);\n    CHECK(graphics_fd >= 0);',
        'int graphics_fd = -1;\n    if (ForceNormalBoot(cmdline, bootconfig)) {\n        graphics_fd = open("/chopin-graphics.erofs", O_RDONLY | O_CLOEXEC);\n        CHECK(graphics_fd >= 0);\n    }'
    )
text = text.replace(marker, checkpoint + marker)
(out/'init.cpp').write_text(text)
def replace_arg(cmd, option, name):
    i=cmd.index(option)+1
    old=cmd[i]
    cmd[i]=str(out/name)
    return old

assert compile_cmd[-1] == str(init_src)
compile_cmd[-1]=str(out/'init.cpp')
compile_cmd.extend(['-I',str(init_src.parent)])
obj = replace_arg(compile_cmd,'-o','stage.o')
replace_arg(compile_cmd,'-MF','stage.d')
rsp = next(arg for arg in link_cmd if arg.startswith('@'))
objects=Path(rsp[1:]).read_text()
assert objects.count(obj)==1
(out/'stage.rsp').write_text(objects.replace(obj,str(out/'stage.o')))
link_cmd[link_cmd.index(rsp)]='@'+str(out/'stage.rsp')
unstripped=replace_arg(link_cmd,'-o','stage.unstripped')
assert unstripped == replace_arg(strip_cmd,'-i','stage.unstripped')
replace_arg(strip_cmd,'-o','init')
replace_arg(strip_cmd,'-d','init.d')
for cmd in (compile_cmd,link_cmd,strip_cmd):
    env=os.environ.copy()
    while '=' in cmd[0]:
        key,value=cmd.pop(0).split('=',1)
        env[key]=value
    subprocess.run(cmd,env=env,check=True)
