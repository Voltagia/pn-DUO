"""Stretch build: which upstream release to build, and which of this fork's releases follow a change upstream made to theirs.

Reads upstream's and this fork's releases (the GitHub API's JSON lists) and writes, for the workflow:
  $GITHUB_OUTPUT  tag, version, prerelease (true/false), build (true/false), why
  notes.md        upstream's release notes, then one line saying Companion ratio is included (only when build is true)
  flags.tsv       <tag> <draft|prerelease|release>: this fork's releases whose state should follow upstream's (withdrawn, or promoted from beta)

The rules are the app's own (android/app/src/main/java/dev/nxnative/android/UpdateCheck.java): a release tag is vX.Y.Z or vX.Y.Z.W, either optionally
followed by -<number>; drafts never count; a pre-release counts only with beta on; the highest version wins. A release needs one .apk asset.

Usage: python3 pick.py <upstream.json> <mine.json> <beta true|false> <tag or ""> <force true|false> <out dir>
"""
import json
import os
import re
import sys

TAG = re.compile(r'[vV]?(\d{1,6})\.(\d{1,6})\.(\d{1,6})(?:\.(\d{1,6}))?(?:-\d{1,4})?')
MARK = '<!-- stretch-build -->'


def version(tag):
    m = TAG.fullmatch(tag or '')
    return None if not m else tuple(int(g or 0) for g in m.groups())


def text(v):
    return '.'.join(str(x) for x in (v if v[3] else v[:3]))


def has_apk(r):
    return any(a.get('name', '').lower().endswith('.apk') for a in r.get('assets') or [])


def main():
    up_path, mine_path, beta, want, force, out = sys.argv[1:7]
    beta, force = beta == 'true', force == 'true'
    up = json.load(open(up_path, encoding='utf-8'))
    mine = {r['tag_name']: r for r in json.load(open(mine_path, encoding='utf-8'))}

    # This fork's releases follow upstream's state: a withdrawn release (a draft again) is withdrawn here too, a beta made a full release is one here too
    flags = []
    by_tag = {r['tag_name']: r for r in up}
    for tag, r in mine.items():
        if MARK not in (r.get('body') or '') or r.get('draft'):
            continue
        u = by_tag.get(tag)
        if u is None or u.get('draft'):
            flags.append((tag, 'draft'))
        elif r.get('prerelease') and not u.get('prerelease'):
            flags.append((tag, 'release'))
    with open(os.path.join(out, 'flags.tsv'), 'w', encoding='utf-8') as f:
        for tag, state in flags:
            f.write(f'{tag}\t{state}\n')

    best = None
    for r in up:
        v = version(r.get('tag_name'))
        if v is None or r.get('draft') or not has_apk(r):
            continue
        if want:
            if r['tag_name'] == want:
                best = (v, r)
            continue
        if r.get('prerelease') and not beta:
            continue
        if best is None or v > best[0]:
            best = (v, r)

    outputs = {'build': 'false', 'tag': '', 'version': '', 'prerelease': 'false', 'why': ''}
    if best is None:
        outputs['why'] = f'no upstream release {want or "to build"}' + ('' if beta or want else ' (pre-releases left out: beta is off)')
    else:
        v, r = best
        tag = r['tag_name']
        outputs.update(tag=tag, version=text(v), prerelease='true' if r.get('prerelease') else 'false')
        had = mine.get(tag)
        if had is not None and not had.get('draft') and not force:
            outputs['why'] = f'{tag} is already released here'
        else:
            outputs['build'] = 'true'
            outputs['why'] = f'{tag} is new here' if had is None else f'{tag} again ({"a draft here" if had.get("draft") else "forced"})'
            body = (r.get('body') or '').rstrip()
            line = (f"**Peanuts Native DUO:** this is Peanuts Native {text(v)} with the DUO changes (Companion ratio with Stretch and Rearrange, "
                    "Export and Import settings). Everything else is the upstream release, unchanged.")
            with open(os.path.join(out, 'notes.md'), 'w', encoding='utf-8') as f:
                f.write(f'{body}\n\n---\n\n{line}\n\n{MARK}\n')
    with open(os.environ.get('GITHUB_OUTPUT', os.path.join(out, 'outputs.txt')), 'a', encoding='utf-8') as f:
        for k, val in outputs.items():
            f.write(f'{k}={val}\n')
    print(outputs['why'])


if __name__ == '__main__':
    main()
