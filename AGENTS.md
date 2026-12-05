# Project instructions

## Publishing preference

For this repository (`kdmn2/xboxunpacker`) only, when the user explicitly
requests an application change, treat publication as part of completing that
request after all checks pass:

- Update the affected source, documentation, tests, version, and `dist/`
  release binary as appropriate for the requested change.
- Run the relevant release and sanitizer test suites before publishing.
- Inspect the diff and confirm there are no secrets or unrelated changes.
- Commit the requested changes, fast-forward `main`, and publish the next patch
  release as the latest non-prerelease release with its binary and checksums.
- Leave historical releases and tags intact. Do not force-push and do not
  overwrite or clobber existing releases.

This preference applies only to future modifications the user explicitly
requests for this project. It does not authorize publishing unrelated changes,
unrequested work, or secrets. The general safety rules still apply: do not
commit, push, publish, or deploy without the user's authorization for the
requested change, and never publish when checks have failed or verification is
blocked.
