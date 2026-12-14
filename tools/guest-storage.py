"""Requires the lab USB uplink and the two existing Alpine guests."""
import json
from guest_pair import pair

results=pair('guest-storage.py',wait=55)
for role,data in results.items():
    if not data['cleaned'] or not data['private_namespace'] or len(data['verified_packages'])!=2:
        raise RuntimeError(role+' incomplete storage test')
    for key in ('overlay','fuse-overlayfs'):
        check=data[key]
        if len(check['mounts'])!=2 or not all(check[field] is True for field in
            ('lower_intact','upper_verified','whiteout_persisted','rename_symlink_fsync','unmounted')):
            raise RuntimeError(role+' failed '+key)
print(json.dumps(results,indent=2))
