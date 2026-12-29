class InnerErr < StandardError; end
class OuterErr < StandardError; end

def detach_like(log)
  attempts = 0
  begin
    attempts += 1
    begin
      log << "inner:#{attempts}"
      raise InnerErr if attempts == 1
    rescue InnerErr
      log << "caught_inner:#{attempts}"
    end
    raise OuterErr if attempts == 1
    log << "done:#{attempts}"
  rescue OuterErr
    log << "retry:#{attempts}"
    retry
  ensure
    log << "ensure:#{attempts}"
  end
end

log = []
detach_like(log)
log.join(",")
