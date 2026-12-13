# Pull Requests

* Make sure you only include relevant changes in your commit(s). In particular, don't re-format
  whole source files as those indentation changes add a lot of unrelated changes to your commit.

* The minimum supported C version is C90 with C++-style comments (GCC, MSVC and Clang support these).

* Make your commits as [atomic as possible](https://www.freshconsulting.com/atomic-commits/).
   * Fundamental question 1: what could we need to revert later?
   * Fundamental question 2: what could we need to cherry-pick?
   * Fundamental question 3: is there an _and_ in the commit message? -> split it!

* Adhere to the commit message [guidelines](https://chris.beams.io/posts/git-commit/):
   * Commit titles should carry the prefix of the subsystem touched, ended with a ':' — as done
     throughout the git history. Common prefixes are "libvncserver:", "libvncclient:", "build:",
     "test:", "CMake:", "examples:" (e.g. "examples/client/SDLvncviewer:"), "common:", "crypto:",
     "threading:", "include:", "README:" or "NEWS:", but there are more! If a commit touches
     several subsystems, list them comma-separated, e.g. "libvncserver,libvncclient:".
     A good way to find common subsystem prefixes is to look into the git history of the project.
   * Keep the commit message short and in the form of "When applied, this commit will ' `<your commit message>`
   * Do _not_ end the subject line with a '.'.
   * Example: `warpdrive: increase fuel capacity to 100k`
