# a class whose name is long (the units' key holds all of it)
module Shop
  module ALongNamespaceOfTheKindLibrariesHave
    module AndAnotherOneInsideIt
      class WrapperOfTheLegacyHandle
      end
    end
  end
end
Long = Shop::ALongNamespaceOfTheKindLibrariesHave::AndAnotherOneInsideIt::WrapperOfTheLegacyHandle
Long.class_eval("def long_name? = self.class.name.size > 64")
p Long.new.long_name?
