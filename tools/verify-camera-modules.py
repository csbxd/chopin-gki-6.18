"""Verify detached PKCS#7 signatures against the build's embedded module certificate.

For this arm64 image and System.map only. This proves correspondence with
the compiled key, not external certification or device boot trust.
"""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import tempfile

footer = b'~Module signature appended~\n'


def require(ok, message):
    if not ok:
        raise ValueError(message)


def certificate(image, symbols):
    wanted = {'_text', 'system_certificate_list', 'system_certificate_list_size', 'module_cert_size'}
    table = {}
    for line in symbols.splitlines():
        fields = line.split()
        if len(fields) == 3 and fields[2] in wanted:
            require(fields[2] not in table, 'duplicate certificate symbol')
            table[fields[2]] = int(fields[0],16)
    require(table.keys() == wanted and image[56:60] == b'ARM\x64', 'unexpected build format')
    def offset(key):
        pos = table[key]-table['_text']
        require(0 <= pos <= len(image)-8, 'symbol beyond image')
        return pos
    def size(key):
        pos = offset(key)
        return int.from_bytes(image[pos:pos+8], 'little')
    pos = offset('system_certificate_list')
    length = size('module_cert_size')
    require(4 < length <= size('system_certificate_list_size') <= len(image)-pos, 'invalid key size')
    require(image[pos:pos+2] == b'\x30\x82', 'unexpected x509 format')
    der = int.from_bytes(image[pos+2:pos+4],'big') + 4
    require(der <= length, 'truncated certificate')
    return image[pos:pos+der]


def verify(dist, manifest):
    image = (dist/'Image').read_bytes()
    cert = certificate(image, (dist/'System.map').read_text())
    modules = json.loads(manifest.read_text())['modules']
    require('chopin-camera.ko' in modules and 'chopin-iic9.ko' in modules, 'missing camera pair')
    with tempfile.TemporaryDirectory() as tmp:
        pem, data, sig = [Path(tmp)/f for f in ['public.pem', 'module', 'module.p7s']]
        subprocess.run(['openssl','x509','-inform','der','-out',pem],input=cert,check=True)
        for name, sha in modules.items():
            require(Path(name).name == name and name.endswith('.ko'), 'bad module path')
            blob = (dist/name).read_bytes()
            require(hashlib.sha256(blob).hexdigest()==sha and blob.endswith(footer), name+' integrity')
            end = len(blob)-len(footer)-12
            length = int.from_bytes(blob[end+8:end+12], 'big')
            require(blob[end:end+8]==b'\0\0\2\0\0\0\0\0' and 0<length<end, name+' PKCS#7 trailer')
            data.write_bytes(blob[:end-length])
            sig.write_bytes(blob[end-length:end])
            # Only the exact public certificate recovered above may sign the payload.
            proc = subprocess.run(['openssl','cms','-verify','-binary','-inform','der',
                                   '-in',sig,'-content',data,'-certfile',pem,'-nointern','-noverify',
                                   '-out','/dev/null'],capture_output=True)
            require(proc.returncode==0, name+' signature mismatch: '+proc.stderr.decode()[:150])
    return dict(kernel_sha256=hashlib.sha256(image).hexdigest(),
                signer_der_sha256=hashlib.sha256(cert).hexdigest(),
                verified_modules=len(modules), verifier='OpenSSL CMS', external_trust_checked=False)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('dist', type=Path)
    parser.add_argument('manifest', type=Path)
    opt = parser.parse_args()
    print(json.dumps(verify(opt.dist, opt.manifest),indent=2))
