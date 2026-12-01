/* Harness for the converted api_ensure_param gem (nfcx_ensure.h): EnsureParam.run calls rb_ensure with a function-pointer
 * body (body_cb, which returns its argument) and the ensure callback unlock_cb (which calls self.unlock). Built with
 * -DGEM_INIT=<the gem's init function> and linked with libmruby.a (run.sh). Exit 0 when the result and the unlock agree. */
#include <stdio.h>
#include <mruby.h>
#include <mruby/compile.h>

void GEM_INIT(mrb_state *mrb);

int main(void)
{
  mrb_state *mrb = mrb_open();
  mrb_value r;
  int ok;
  if (!mrb) return 1;
  GEM_INIT(mrb);
  r = mrb_load_string(mrb,
    "module EnsureParam; def self.unlock; $log << :unlock; end; end; "
    "$log = []; (EnsureParam.run(42) == 42) && ($log == [:unlock])");
  ok = mrb_test(r);
  if (mrb->exc) {
    printf("FAIL: an exception was raised\n");
    mrb_close(mrb);
    return 1;
  }
  mrb_close(mrb);
  if (!ok) {
    printf("FAIL: EnsureParam.run did not return its argument, or unlock did not run once\n");
    return 1;
  }
  printf("ensure param: OK\n");
  return 0;
}
