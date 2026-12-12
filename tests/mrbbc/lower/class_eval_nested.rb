class EvalTarget
  LEXICAL = 13
end
class DefinitionSite
  LEXICAL = 29
  ::EvalTarget.class_eval do
    module_exec(31) do |arg|
      define_method(:argument) { arg }
      def answer
        LEXICAL
      end
    end
  end
end
[EvalTarget.new.answer, EvalTarget.new.argument]
