"""Run the same bounded Python work in the KVM guest and the container."""
import json
from guest_pair import pair

results=pair('guest-runtime.py')
for role in results:
    checks=results[role]['checks']
    if (results[role]['arch']!='aarch64' or checks['processes'].get('fork_wait')!=42 or
        not checks['durable_file'].get('fsync_rename_mmap') or
        not all(checks[key] is True for key in ('fd_passing','events','timers','pseudo_terminal'))):
        raise SystemExit('mandatory guest exercise failed in '+role)
print(json.dumps(results,indent=2))
