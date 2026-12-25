x: m.o n.o
	$(CXX) $^ -lz -o $@
%.o: %.cpp n.h
	$(CXX) $(CXXFLAGS) -c $< -o $@
install: x
	mkdir -p $(PREFIX)/bin; cp x $(PREFIX)/bin
