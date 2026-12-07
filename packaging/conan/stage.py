import argparse
import json
import shutil
import subprocess
import tarfile
import tempfile
from pathlib import Path


RECIPE = Path(__file__).resolve().parent


def git(directory, *args, **kwargs):
    subprocess.run(["git", "-C", str(directory), *args], check=True, **kwargs)


def stage(output, local_repos, bgfx_repo):
    lock = json.loads((RECIPE / "source-lock.json").read_text(encoding="utf-8"))
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".bgfx-conan-", dir=output.parent) as temp:
        scratch = Path(temp)
        staged = scratch / "recipe"
        staged.mkdir()
        for filename in ("conanfile.py", "source-lock.json"):
            shutil.copyfile(RECIPE / filename, staged / filename)
        (staged / "test_package").mkdir()
        shutil.copyfile(RECIPE / "test_package/conanfile.py", staged / "test_package/conanfile.py")

        for name, entry in lock["dependencies"].items():
            commit = entry["commit"]
            if name == "bgfx":
                repository = bgfx_repo
            elif local_repos is None:
                repository = scratch / name
                repository.mkdir()
                git(repository, "init", "--quiet", "--bare")
                git(repository, "fetch", "--no-tags", "--depth=1", entry["repository"], commit)
            else:
                repository = local_repos / name

            destination = staged / "upstream" / entry["directoryName"]
            destination.mkdir(parents=True)
            with tempfile.TemporaryFile() as archive:
                pathspec = (".", ":(exclude)packaging", ":(exclude)docs/superpowers") if name == "bgfx" else ()
                git(repository, "archive", "--format=tar", commit, "--", *pathspec, stdout=archive)
                archive.seek(0)
                with tarfile.open(fileobj=archive, mode="r:") as source:
                    source.extractall(destination, filter="data")

        staged.rename(output)


def main():
    parser = argparse.ArgumentParser(description="Stage the pinned BGFX Conan recipe.")
    parser.add_argument("output", type=Path, help="new directory for the staged recipe")
    parser.add_argument("--local-repos", type=Path,
                        help="directory containing local bx, bimg, and bgfx.cmake Git repos")
    parser.add_argument("--bgfx-repo", type=Path, default=RECIPE.parents[1],
                        help="fork checkout containing the commit pinned in source-lock.json")
    args = parser.parse_args()
    output = args.output.resolve()
    if output.exists():
        parser.error(f"output already exists: {output}")
    stage(output, args.local_repos, args.bgfx_repo.resolve())
    print(f"Staged BGFX Conan recipe in {output}")


if __name__ == "__main__":
    main()
