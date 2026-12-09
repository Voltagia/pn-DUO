"""DUO build: which upstream release to build, this fork's version for it, and which of this fork's releases follow a change upstream made to theirs.

Reads upstream's and this fork's releases (the GitHub API's JSON lists) and writes, for the workflow:
  $GITHUB_OUTPUT  tag, version (upstream's tag and version: the rebase, and the app's versionName, which the build kits are fetched by),
                  duo_tag, duo_version (this fork's own release), prerelease (true/false), build (true/false), why
  notes.md        this build's own release notes (notes()): only what is new since the previous release, from CHANGES.md's Next section, and the
                  Peanuts Native version it is built on, with a link to upstream's notes when that changed (only when build is true)
  flags.tsv       <tag> <draft|prerelease|release>: this fork's releases whose state should follow upstream's (withdrawn, or promoted from beta)

This fork's versions are its own, from 1.0.0: a new upstream release raises the middle number (1.1.0, 1.2.0), a release of this fork's own changes on the
same upstream release (force) the last one (1.1.1). The app compares them, not upstream's, for its updates (BuildConfig.PN_RELEASE_VERSION). Each release
names the upstream tag it is built on in its marker (<!-- duo-build upstream=v0.1.11-1 -->); one from before this scheme is tagged with it.

The rules are the app's own (android/app/src/main/java/dev/nxnative/android/UpdateCheck.java): a release tag is vX.Y.Z or vX.Y.Z.W, either optionally
followed by -<number>; drafts never count; a pre-release counts only with beta on; the highest version wins. A release needs one .apk asset.

Usage: python3 pick.py <upstream.json> <mine.json> <beta true|false> <tag or ""> <force true|false> <out dir>
       python3 pick.py roll <duo version>   (a release published: CHANGES.md's Next becomes that version's section)
"""
import json
import os
import re
import sys

TAG = re.compile(r'[vV]?(\d{1,6})\.(\d{1,6})\.(\d{1,6})(?:\.(\d{1,6}))?(?:-\d{1,4})?')
MARK = re.compile(r'<!-- (?:duo|stretch)-build(?: upstream=(\S+))? -->')   # stretch-build: the marker of releases up to 1.0.0


def version(tag):
    m = TAG.fullmatch(tag or '')
    return None if not m else tuple(int(g or 0) for g in m.groups())


def text(v):
    return '.'.join(str(x) for x in (v if v[3] else v[:3]))


def has_apk(r):
    return any(a.get('name', '').lower().endswith('.apk') for a in r.get('assets') or [])


CHANGES = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'CHANGES.md')
NEXT = re.compile(r'^## Next[ \t]*$', re.M)


def next_items(path=CHANGES):
    """The '- ' lines under '## Next' in CHANGES.md: what this fork changed since its last release"""
    try:
        body = open(path, encoding='utf-8').read()
    except OSError:
        return []
    m = NEXT.search(body)
    if not m:
        return []
    rest = body[m.end():]
    stop = re.search(r'^## ', rest, re.M)
    return [l.rstrip() for l in (rest[:stop.start()] if stop else rest).splitlines() if l.startswith('- ')]


def roll(duo, path=CHANGES):
    """A published release: its Next section becomes '## <duo>', and an empty Next starts above it. False when there was no Next"""
    body = open(path, encoding='utf-8').read()
    m = NEXT.search(body)
    if not m:
        return False
    items = next_items(path)
    rest = body[m.end():]
    stop = re.search(r'^## ', rest, re.M)
    tail = rest[stop.start():] if stop else ''
    released = '\n'.join(items) if items else "- No changes of DUO's own: a rebuild on a new Peanuts Native release."
    body = body[:m.start()] + f'## Next\n\n## {duo}\n\n{released}\n\n' + tail
    with open(path, 'w', encoding='utf-8', newline='\n') as f:
        f.write(body.rstrip('\n') + '\n')
    return True


def notes(duo, v, upstream_url, upstream_tag, prev=None, items=None):
    """The release's notes, which the app also shows as its changelog: only what is new since this fork's previous release (prev: its version, the upstream
    version it was built on and that tag), not the whole list of DUO changes, and not a copy of upstream's (the workflow adds the APK's digest and signer)"""
    items = next_items() if items is None else items
    base = f'[Peanuts Native {v}]({upstream_url})'
    if prev is None:
        head = f'**Peanuts Native DUO {duo}** is the first DUO release, built on {base}.'
    elif prev[2] == upstream_tag:
        head = f'**Peanuts Native DUO {duo}** is built on {base}, as DUO {prev[0]} was.'
    else:
        head = (f'**Peanuts Native DUO {duo}** is built on {base}; DUO {prev[0]} was on Peanuts Native {prev[1]}. '
                f'For what is new in Peanuts Native, see [its release notes]({upstream_url}).')
    listed = '\n'.join(items) if items else "- No changes of DUO's own: this release brings the new Peanuts Native version."
    return f"""{head}

## New in DUO {duo}

{listed}

<!-- duo-build upstream={upstream_tag} -->
"""


def main():
    if sys.argv[1:2] == ['roll']:   # pick.py roll <duo version>: the release workflow, once it publishes
        print('CHANGES.md: Next released as ' + sys.argv[2] if roll(sys.argv[2]) else 'CHANGES.md has no Next section')
        return
    up_path, mine_path, beta, want, force, out = sys.argv[1:7]
    beta, force = beta == 'true', force == 'true'
    up = json.load(open(up_path, encoding='utf-8'))
    # This fork's releases made by this workflow, each with the upstream tag it is built on
    mine = []
    for r in json.load(open(mine_path, encoding='utf-8')):
        m = MARK.search(r.get('body') or '')
        if m:
            mine.append((m.group(1) or r['tag_name'], r))
    duo_versions = [version(r['tag_name']) for _, r in mine if not r.get('draft')]
    top = max((v for v in duo_versions if v and v[0] >= 1), default=None)
    # The previous release (the newest published one): its version and the upstream release it was built on, for the notes
    prev = None
    for up_tag, r in mine:
        dv = version(r['tag_name'])
        if top is not None and dv == top and not r.get('draft'):
            uv = version(up_tag)
            prev = (text(dv), text(uv) if uv else up_tag, up_tag)

    # This fork's releases follow upstream's state: a withdrawn release (a draft again) is withdrawn here too, a beta made a full release is one here too
    flags = []
    by_tag = {r['tag_name']: r for r in up}
    for up_tag, r in mine:
        if r.get('draft'):
            continue
        tag = r['tag_name']
        u = by_tag.get(up_tag)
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

    outputs = {'build': 'false', 'tag': '', 'version': '', 'duo_tag': '', 'duo_version': '', 'prerelease': 'false', 'why': ''}
    if best is None:
        outputs['why'] = f'no upstream release {want or "to build"}' + ('' if beta or want else ' (pre-releases left out: beta is off)')
    else:
        v, r = best
        tag = r['tag_name']
        outputs.update(tag=tag, version=text(v), prerelease='true' if r.get('prerelease') else 'false')
        had = any(t == tag and not m.get('draft') for t, m in mine)
        if had and not force:
            outputs['why'] = f'{tag} is already released here'
        else:
            # The next version: 1.0.0 first; a new upstream release raises the middle number, this fork's own changes on the same one the last
            duo = (1, 0, 0) if top is None else (top[0], top[1] + 1, 0) if not had else (top[0], top[1], top[2] + 1)
            duo_text = '.'.join(map(str, duo))
            outputs.update(build='true', duo_tag=f'v{duo_text}', duo_version=duo_text)
            outputs['why'] = f'{tag} is new here: DUO {duo_text}' if not had else f'{tag} again (forced): DUO {duo_text}'
            url = r.get('html_url') or f"https://github.com/{os.environ.get('UPSTREAM', 'igawa6/peanuts-native')}/releases/tag/{tag}"
            with open(os.path.join(out, 'notes.md'), 'w', encoding='utf-8') as f:
                f.write(notes(duo_text, text(v), url, tag, prev))
    with open(os.environ.get('GITHUB_OUTPUT', os.path.join(out, 'outputs.txt')), 'a', encoding='utf-8') as f:
        for k, val in outputs.items():
            f.write(f'{k}={val}\n')
    print(outputs['why'])


if __name__ == '__main__':
    main()
