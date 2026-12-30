executable('vibeos-charge-limit', 'vibeos-charge-limit.c', install: true, install_dir: get_option('sbindir'))
# its functions on made-up power supplies in a temporary directory: no device, no root
test('charge-limit', executable('charge-limit-test', 'tests/charge-limit-test.c'))
