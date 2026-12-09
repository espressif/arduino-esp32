from pytest_embedded import Dut


def test_update_partition_label(dut: Dut):
    dut.expect_unity_test_output(timeout=300)
