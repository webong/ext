#!/usr/bin/env python3
"""Decides whether a finished Engine, Base, Runtime or Release run should be re-run once.

GitHub cancels a job that no hosted runner picked up ("The job was not acquired by Runner of type
hosted even after multiple attempts"), which happens to macOS arm64 cells when GitHub is short of
those runners. Such a job ran no steps. A run whose only problems are jobs like that (and the
result job that reports them) is re-run once, failed and cancelled jobs only, by rerun.yml. A run
with a real failure, or one already re-run, is left alone.

Usage: rerun_unacquired.py JOBS_JSON   (the jobs of the run's first attempt, as the jobs API lists them)
Prints the unacquired jobs and exits 0 to re-run, 1 not to. Standard library only.
"""
import json
import sys


def unacquired(job):
    return job["conclusion"] == "cancelled" and not job.get("steps") and not job.get("runner_name")


def is_result(job):
    return job["name"].endswith(" result")


def should_rerun(jobs):
    """The unacquired jobs, when they are the run's only problems; otherwise none."""
    held = [job for job in jobs if unacquired(job)]
    other = [job for job in jobs if not unacquired(job) and not is_result(job)
             and job["conclusion"] not in ("success", "skipped", "neutral")]
    return [] if other else held


def main():
    with open(sys.argv[1]) as f:
        data = json.load(f)
    jobs = data["jobs"] if isinstance(data, dict) else data
    held = should_rerun(jobs)
    for job in held:
        print(f"not acquired: {job['name']}")
    if not held:
        print("nothing to re-run: no unacquired job, or a job really failed")
    return 0 if held else 1


if __name__ == "__main__":
    sys.exit(main())
