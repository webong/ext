import unittest
from rerun_unacquired import should_rerun


def job(name, conclusion, steps=13, runner="GitHub Actions 1"):
    return {"name": name, "conclusion": conclusion, "steps": [{}] * steps, "runner_name": runner}


class RerunTest(unittest.TestCase):
    def test_reruns_jobs_no_runner_took(self):
        jobs = [job("checks / runtime/go (native, macos-latest)", "cancelled", 0, ""),
                job("checks / runtime/go (sdk, ubuntu-latest)", "success"),
                job("checks / Runtime result", "failure")]
        self.assertEqual([j["name"] for j in should_rerun(jobs)], ["checks / runtime/go (native, macos-latest)"])

    def test_leaves_a_real_failure(self):
        jobs = [job("checks / runtime/go (native, macos-latest)", "cancelled", 0, ""),
                job("checks / runtime/go (sdk, ubuntu-latest)", "failure"),
                job("checks / Runtime result", "failure")]
        self.assertEqual(should_rerun(jobs), [])

    def test_leaves_a_job_cancelled_while_running(self):
        jobs = [job("checks / runtime/go (native, macos-latest)", "cancelled"),
                job("checks / Runtime result", "failure")]
        self.assertEqual(should_rerun(jobs), [])

    def test_nothing_to_rerun(self):
        self.assertEqual(should_rerun([job("checks / Runtime result", "failure")]), [])


if __name__ == "__main__":
    unittest.main()
