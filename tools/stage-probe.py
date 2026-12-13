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

commands, out = map(lambda x: Path(x).resolve(), sys.argv[1:])
compile_cmd, link_cmd, strip_cmd = map(shlex.split, commands.read_text().splitlines())
out.mkdir(parents=True,exist_ok=True)
init_src = Path('system/core/init/first_stage_init.cpp')
text = init_src.read_text()
marker = '    struct stat new_root_info{};'
assert text.count(marker)==1 and text.index('fsm->DoFirstStageMount()') < text.index(marker)
text = text.replace('#include <unistd.h>', '#include <unistd.h>\n#include <sys/reboot.h>')
text = text.replace(marker, '''    if (!IsRecoveryMode()) {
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
''' + marker)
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
