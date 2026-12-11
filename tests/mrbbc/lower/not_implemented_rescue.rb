# NotImplementedError and ScriptError: raised by a program and rescued by name, by ScriptError and by Exception, and not by
# a bare rescue (StandardError); its class chain
class Base
  def kinds = raise(NotImplementedError, "#{self.class} must implement kinds")
end

def all
  out = []
  begin
    Base.new.kinds
  rescue NotImplementedError => e
    out << "#{e.class}: #{e.message}"
  end
  begin
    raise NotImplementedError
  rescue ScriptError => e
    out << e.class.to_s << e.message
  end
  out << begin
    begin
      raise NotImplementedError, 'inner'
    rescue => e
      'standard caught'
    end
  rescue Exception => e
    "outer #{e.message}"
  end
  out << NotImplementedError.superclass.to_s << ScriptError.superclass.to_s
  out
end

all
