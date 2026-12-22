### Fixed — the quickstart starts from an empty folder, and its weekly CI job runs again (#3189, #3191)

**The quickstart in `README.md` and `docs/getting-started.md` now clones `alp-sdk` into a new `alp-workspace/` folder.** `tan bootstrap` builds the west workspace in the folder that holds the checkout. If anything else is in that folder, it first moves the checkout into `alp-workspace/`, and the commands after it in the quickstart then pointed at the old location. The weekly `onramp-clean-container` job failed the same way and now uses the same layout. The comments after `tan bootstrap` and `tan doctor` are now on their own lines, because zsh passes them to the command when you paste the block.

`west sdk install` in `pr-twister.yml` and `onramp-clean-container.yml` now passes the job's token, so it no longer fails when other jobs on the same runner address have used up the anonymous GitHub API limit.
