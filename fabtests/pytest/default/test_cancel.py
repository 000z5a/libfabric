import pytest

@pytest.mark.pr_ci
@pytest.mark.unit
def test_cancel(cmdline_args):
    from common import UnitTest
    test = UnitTest(cmdline_args, "fi_cancel_test")
    test.run()
