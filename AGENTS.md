# The PIT! 4.18

## Third-party software

Do not download or install third-party software without explicit direction
from the user. This applies to standalone binaries, dependencies fetched by
build tools or package managers, and downloads for temporary use in `/tmp`.

## Temporary files

Use a task-specific directory for work under `/tmp` when practical.
Before ending a task, remove all files, directories, and other artifacts
you created under `/tmp`, including after failures or cancellations.
