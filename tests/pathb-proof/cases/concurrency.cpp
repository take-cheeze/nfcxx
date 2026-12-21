struct Mutex {
    void lock() acquires(this);
    void unlock() releases(this);
};

Mutex a;
Mutex b;
unsigned shared_counter guarded_by(a) = 0;

void good() {
    a.lock();
    shared_counter = shared_counter + 1;
    a.unlock();
}

void forgot() {
    a.lock();
}

void racy_read() {
    unsigned x = shared_counter;
    (void)x;
}

void order_ab() {
    a.lock();
    b.lock();
    b.unlock();
    a.unlock();
}

void order_ba() {
    b.lock();
    a.lock();
    a.unlock();
    b.unlock();
}
