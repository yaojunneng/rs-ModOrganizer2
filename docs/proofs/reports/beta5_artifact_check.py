import hashlib, os, re, sys
repo = r'C:\Users\yaojunneng\Desktop\RUST MO2'
zip_p = os.path.join(repo, 'MO2-2.5.2-Rust-Portable.zip')
size = os.path.getsize(zip_p)
sha = hashlib.sha256(open(zip_p, 'rb').read()).hexdigest().upper()
exp_size = 197031586
exp_sha = '3D73FA30608FF73018928186FF096292613EA37C5C4BA2E7D69CAE9E4D27DC15'
assert size == exp_size, (size, exp_size)
assert sha == exp_sha, sha
notes = open(os.path.join(repo, 'docs/releases/v2.5.2-rs-beta.5.md'), encoding='utf-8').read()
readme = open(os.path.join(repo, 'README.md'), encoding='utf-8').read()
assert exp_sha in notes and format(exp_size, ',') in notes
assert exp_sha in readme and 'v2.5.2-rs-beta.5' in readme
assert 'v2.5.2-rs-beta.4' in readme
assert notes.startswith('# MO2 2.5.2') and notes.count('## ') >= 5
print('BETA5_ARTIFACT_AND_DOCS_OK size=' + str(size) + ' sha=' + sha[:16])