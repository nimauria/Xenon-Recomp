# Copyright, provenance and takedown response

Xenon is an independent interoperability and preservation project. It is not affiliated with Microsoft, Xbox, Bandai Namco or any other platform or game rights holder. The MIT licence applies only to material the contributors have the right to license; third-party material retains its own licence.

## Contribution and release requirements

- Submit only original work or material with a documented licence or permission compatible with the intended distribution. Record upstream URLs, revisions, authors and licence notices for reused code and research. Do not rely on a disclaimer or attribution alone.
- Do not commit retail game executables, generated translations of proprietary game code, game data, firmware, leaked SDKs, title updates, DLC, unauthorized keys or other proprietary material. Use synthetic or appropriately licensed test fixtures. Keep private game captures, logs and analysis that reproduce protected expression out of public history.
- Describe the source of research and distinguish observed behaviour, independently authored code and third-party implementations. Review AI-assisted work for provenance and licensing just like other contributions.
- Review binary builds and release archives separately, including dependency licences, required notices and source-availability obligations. Do not assume a source scan checks releases.
- Keep evidence of permission and development provenance privately when it contains confidential or personal information. Do not publish personal information, proprietary reference material or legal correspondence.

## Automated checks

The copyright guard is a limited screening tool for likely retail-content filenames, generated/local directories and executable headers. It does not establish ownership, detect all copied code or enforce legal compliance. A failure requires human review, not a renamed file or an undocumented bypass. Review every flagged file and its provenance; if a legitimate synthetic fixture needs an exception, document the exact path, source and hash, and review the guard change independently.

Run `python3 tools/copyright_guard.py` for a full tracked working-tree scan, or pass `--base <commit>` to review changed files relative to a known commit. The workflow scans changed paths on pushes and pull requests, and the full tree on manual dispatch (or when no comparison commit is available). It does not inspect historical commits, external LFS contents, nested repositories, untracked files or published release artifacts.

## Reporting a copyright concern

For a genuine concern, use GitHub's official copyright claims process: https://github.com/contact/dmca. For an informal licensing question, contact the maintainer privately through an established project contact channel; do not include proprietary material or personal information in public issues. Identify the work, exact affected repository and file or release, relevant rights, and authority to act. This is not a prerequisite to a valid statutory notice.

## Maintainer incident checklist

1. Preserve the original notice, mail headers, timestamps, affected URLs, commit IDs, repository mirrors, and relevant licence and development records offline. Do not publish the claimant's private information. Avoid deleting or rewriting evidence.
2. Verify the message through GitHub's official support channel. Independently verify a purported representative with the rights holder using official contact details, not just those in the notice.
3. Identify the precise material and legal basis of the complaint. Review claims against generic framework code separately from game-specific modules, and assess copyright claims separately from anti-circumvention allegations. Request clarification and narrowly scoped remediation where appropriate.
4. Respond promptly through the original verified GitHub case; note the deadline and provide relevant provenance evidence. If impersonation or deliberate misrepresentation is suspected, request review of the claimant's authority and possible abuse, without asserting fraud as established fact.
5. If a valid complaint identifies unauthorized material, consult counsel about appropriate removal, including history and releases. Preserve evidence securely; do not republish disputed material to bypass enforcement.
6. If content is disabled by mistake or misidentification, consider a formal counter-notice only after evaluating the claim and consulting qualified counsel. Counter-notices contain legally consequential declarations, contact information and jurisdiction consent, and may be shared with the claimant. For eligible anti-circumvention claims, ask GitHub about its Developer Defense Fund referral. Do not automatically submit a counter-notice or assume that it applies to every claim.
7. Keep a private incident log, document costs and disruption, and retain backups of code, issues, pull requests, releases and other project records. Communicate publicly only verified facts.

Official references:
- https://docs.github.com/en/site-policy/content-removal-policies/dmca-takedown-policy
- https://docs.github.com/en/site-policy/content-removal-policies/guide-to-submitting-a-dmca-counter-notice
- https://support.github.com/

These measures reduce accidental distribution and improve incident readiness; they cannot prevent a takedown or guarantee a legal outcome.

## Framework boundary

Keep title-specific patches and assets in Xenon-Modules; generic hardware and system behaviour belongs in Xenon-Recomp. Record research in docs/development/RESEARCH_PROVENANCE.md and preserve THIRD_PARTY_NOTICES.md and THIRD_PARTY_SOURCE_OFFER.md. Review the actual code and distributed binary contents before representing them as independent or licensed.
