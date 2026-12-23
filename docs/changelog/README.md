# Changelog site

The changelog at <https://ourseraphiel.github.io/NiriCapture/> is generated from
`releases.json` in this directory. The data is the single source of truth;
`docs/index.html` is generated output, committed so the page can be previewed
without building it.

| File | Purpose |
| --- | --- |
| `releases.json` | Release entries (newest first) and the optional Unreleased section |
| `template.html` | Page layout and inline CSS |
| `build.py` | Validates the data and writes `docs/index.html` (Python 3 standard library only) |
| `../../.github/workflows/pages.yml` | Checks that the page is current and deploys it to GitHub Pages |

## Entry formats

NiriCapture releases use the tag `v<version>` and a `platform` field:

```json
{
  "tag": "v0.8.0",
  "version": "0.8.0",
  "platform": "niri",
  "published_at": "2026-12-16T16:36:19Z",
  "headline": "One-line theme of the release",
  "sections": [{ "title": "New", "items": ["..."] }]
}
```

Add `"prerelease": true` while the GitHub release is marked as a prerelease, and
remove it when that changes. `--verify-github` fails if the two disagree.

Historical upstream entries keep their `hyprland` field and tag
(`v<version>-v<hyprland>`, or the older `v<version>-<hyprland>` form). They also
pin `"repository": "gfhdhytghd/HyprCapture"` so their release and issue links
continue to point at upstream even though the page belongs to NiriCapture. The
validator checks each form and the generator renders both without a separate
template.

## Updating

While developing, add user-facing changes to `unreleased.sections`.

When publishing a release:

1. Publish the GitHub release on `ourseraphiel/NiriCapture` first, so its UTC
   `published_at` timestamp exists, and create the matching `v<version>` tag.
2. Move the Unreleased items into a new entry at the **top** of `releases` using
   the NiriCapture format above. Copy `published_at` exactly from GitHub:
   `gh api repos/ourseraphiel/NiriCapture/releases/tags/v<version> --jq .published_at`.
3. Set `unreleased.since` to the new tag and reset its sections, or delete the
   `unreleased` object if there are no pending changes.
4. Regenerate and verify:

   ```sh
   python3 docs/changelog/build.py
   python3 docs/changelog/build.py --check
   gh api repos/ourseraphiel/NiriCapture/releases --paginate \
     | python3 docs/changelog/build.py --verify-github -
   ```

   `--verify-github` checks NiriCapture entries against the NiriCapture
   repository; historical upstream entries are validated by the data schema but
   are not expected to exist as releases on this fork.
5. Commit `releases.json` and `docs/index.html` together. Pushing to
   `niri-port` deploys the site; the workflow fails if `docs/index.html` is
   stale.

For a local release-prepared commit that has not been published yet, use the
current UTC time as `published_at` and replace it with the exact GitHub value
after publication. `--verify-github` cannot pass until the release actually
exists on GitHub.

Items accept `` `code` `` spans, and `#123` links to the matching issue or pull
request in the entry's repository. Write for users: describe what changed and
why it matters, not commit subjects.

To build the release package alongside the changelog update, follow
[`../releasing.md`](../releasing.md).

The tag `v0.2.3-0.55` is an extra tag on the same commit as `v0.2.3-0.55.4`. It has
no GitHub release, so it is intentionally not listed.

## One-time setup

In the repository settings, set **Pages → Build and deployment → Source** to
**GitHub Actions**. The workflow runs on pushes to `niri-port` (the default
branch) that touch `docs/**` or the workflow file.
