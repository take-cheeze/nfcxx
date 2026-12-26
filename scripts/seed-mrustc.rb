#!/usr/bin/env ruby
# frozen_string_literal: true
# Make what the first build on a machine would have to (docs/notes/mrustc-speed.md, "The assembly that all programs share"):
# the compiler's image, the linked library that programs are written into, and the compiled instances of the standard
# library that programs mostly use. It builds a few programs that nobody runs, with everyday uses of the library and the types
# that go with them; scripts/mrustc-monomir.sh keeps what comes of that where every build looks. (Plain programs, one per
# subject: a macro or an environment variable in a source would keep its functions out of the cache.)
#   ruby scripts/seed-mrustc.rb        run by scripts/setup-mrustc.sh; again after a change of the translator or its options
#   PARLEVEL=<n>   parallel builds (default: the number of CPUs, 4 at most)
require "digest"
require "etc"
require "tmpdir"

VECTOR = <<'RS'
fn main() {
    let mut v: Vec<TYPE> = Vec::new();
    v.push(ONE);
    v.push(TWO);
    let mut w: Vec<TYPE> = Vec::with_capacity(4);
    w.extend_from_slice(&v);
    w.insert(0, ONE);
    w.extend(v.iter().cloned());
    w.reserve(8);
    w.truncate(3);
    w.sort_by(|a, b| b.partial_cmp(a).unwrap());
    w.reverse();
    w.swap(0, 1);
    println!("{:?} {:?} {} {}", v, w.clone(), w.len(), w.contains(&TWO));
    println!("{:?} {:?} {:?} {:?}", w.pop(), w.first(), w.last(), w.get(1));
    println!("{:?} {}", w.remove(0), v == w);
    for x in &v { print!("{} ", x); }
    for x in v.iter_mut() { *x = ONE; }
    for (i, x) in v.iter().enumerate() { print!("{} {:?}", i, x); }
    for x in v.iter().rev() { print!("{}", x); }
    for x in w { print!("{}", x); }
    let made = vec![ONE; 5];
    let b: Box<[TYPE]> = made.into_boxed_slice();
    println!("{:?} {:?}", &b[1..3], b.iter().skip(1).take(2).collect::<Vec<_>>());
    v.clear();
    println!("{}", v.is_empty());
}
RS

NUMBER = <<'RS'
fn numbers(text: &str) {
    let v: Vec<TYPE> = (0..10).map(|x| x as TYPE).collect();
    let sum: TYPE = v.iter().sum();
    println!("{} {} {:?} {:?}", sum, v.iter().copied().product::<TYPE>(), v.iter().max(), v.iter().copied().min());
    println!("{:>8} {:<8} {:04} {:x} {:#x} {:b}", v[0], v[1], v[2], v[3], v[4], v[5]);
    println!("{:?} {}", text.parse::<TYPE>(), text.trim().parse::<TYPE>().unwrap_or(0));
    println!("{:?} {:?} {:?}", v[1].checked_add(v[2]), v[1].checked_mul(v[2]), Some(v[1]));
    println!("{} {} {}", v[1].wrapping_mul(v[2]), v[1].saturating_sub(v[2]), v[2].pow(3));
    let mut sorted = v.clone();
    sorted.sort();
    sorted.sort_unstable();
    sorted.dedup();
    println!("{:?} {:?}", sorted.binary_search(&v[3]), v.iter().fold(0, |a, b| a ^ b));
    for i in v[1]..v[4] { print!("{}", i); }
    for i in v[1]..=v[4] { print!("{}", i); }
    for i in (v[1]..v[4]).rev() { print!("{}", i); }
    for i in (v[1]..v[4]).step_by(2) { print!("{}", i); }
    println!("{}", v[7].to_string());
}
fn main() { numbers("12"); }
RS

TEXT = <<'RS'
fn text() -> Result<(), Box<dyn std::error::Error>> {
    let mut s = String::new();
    s.push_str("one two");
    s.push('x');
    s += " three";
    s.insert(0, ' ');
    let words: Vec<&str> = s.split_whitespace().collect();
    let owned: Vec<String> = s.split(' ').map(|w| w.to_string()).collect();
    println!("{} {} {:?} {:?}", words.join(","), owned.join("-"), words, owned);
    println!("{} {} {}", s.trim(), s.to_uppercase(), s.to_lowercase());
    println!("{:?} {:?} {}", s.find("two"), s.find('t'), s.replace("two", "2"));
    println!("{} {} {}", s.contains("two"), s.starts_with("one"), s.ends_with("three"));
    for c in s.chars() { print!("{}", c); }
    for (i, c) in s.char_indices() { print!("{}{:?}", i, c); }
    for b in s.bytes() { print!("{:02x}", b); }
    for line in s.lines() { println!("{line}"); }
    println!("{} {:?}", s.chars().rev().collect::<String>(), s.chars().next());
    println!("{:?} {:?}", s.split_once('t'), s.split(',').next());
    println!("{} {:?} {:10}|{:>10}|{:^10}|", &s[1..3], s.len(), "a", "b", s);
    println!("{:?}", s.pop());
    println!("{:?} {}", std::str::from_utf8(s.as_bytes())?, String::from_utf8_lossy(s.as_bytes()));
    println!("{} {}", String::from_utf8(s.clone().into_bytes())?, "ab".repeat(3));
    println!("{} {:.3} {:8.2} {:?} {:e}", 1.5f64, 2.5f64, 3.5f64, 4.5f64, 5.5f64);
    println!("{:?} {} {}", "1.5".parse::<f64>()?, 1.5f32, 2.0f64.sqrt());
    let n: i32 = "12".parse()?;
    println!("{}", format!("{n}{:?}{:?}{}", (1, 2), [1, 2, 3], 'c'));
    eprintln!("{} {}", n, s);
    Ok(())
}
fn main() {
    let start = std::time::Instant::now();
    if let Err(e) = text() { eprintln!("{}", e); std::process::exit(1); }
    println!("{:?} {}", start.elapsed(), start.elapsed().as_secs_f64());
}
RS

MAPS = <<'RS'
use std::collections::{BTreeMap, HashMap, HashSet, VecDeque};
fn maps() {
    let mut a: HashMap<String, i32> = HashMap::new();
    a.insert("a".to_string(), 1);
    *a.entry("b".to_string()).or_insert(0) += 1;
    for (k, v) in &a { println!("{} {}", k, v); }
    println!("{:?} {} {:?}", a.get("a"), a.contains_key("a"), a.len());
    println!("{:?}", a.remove("b"));
    let mut b: HashMap<String, usize> = HashMap::new();
    *b.entry(String::from("b")).or_insert(0) += 1;
    let mut sorted: Vec<(String, usize)> = b.into_iter().collect();
    sorted.sort_by(|x, y| y.1.cmp(&x.1).then(x.0.cmp(&y.0)));
    println!("{:?}", sorted);
    let mut c: HashMap<&str, i32> = HashMap::new();
    c.insert("a", 1);
    println!("{:?} {:?}", c.get("a"), c);
    let mut d: HashMap<u32, u32> = HashMap::new();
    d.insert(1, 2);
    println!("{:?} {:?} {}", d.get(&1), d.keys().copied().max(), d.values().sum::<u32>());
    let mut e: HashMap<u64, u64> = HashMap::new();
    e.insert(1, 2);
    println!("{:?}", e.get(&1));
    println!("{:?}", e.remove(&1));
    let mut s: HashSet<String> = HashSet::new();
    println!("{} {}", s.insert("a".to_string()), s.contains("a"));
    let t: HashSet<i32> = vec![1, 2, 3].into_iter().collect();
    println!("{} {}", t.contains(&1), t.len());
    let mut m: BTreeMap<String, i32> = BTreeMap::new();
    m.insert("a".to_string(), 1);
    *m.entry("b".to_string()).or_insert(0) += 1;
    for (k, v) in &m { println!("{} {}", k, v); }
    println!("{:?} {:?}", m.get("a"), m);
    let mut n: BTreeMap<i32, String> = BTreeMap::new();
    n.insert(1, "a".to_string());
    println!("{:?} {:?}", n.get(&1), n);
    let mut q: VecDeque<i32> = VecDeque::new();
    q.push_back(1);
    q.push_front(2);
    println!("{:?} {:?} {}", q.pop_front(), q.pop_back(), q.len());
}
fn main() { maps(); }
RS

SHARED = <<'RS'
use std::rc::Rc;
use std::sync::{mpsc, Arc, Mutex};
fn shared() {
    let r = Rc::new(std::cell::RefCell::new(vec![1i32]));
    let r2 = Rc::clone(&r);
    r2.borrow_mut().push(2);
    println!("{} {:?}", Rc::strong_count(&r), r.borrow());
    let c = std::cell::Cell::new(1i32);
    c.set(c.get() + 1);
    let total = Arc::new(Mutex::new(0i32));
    let (tx, rx) = mpsc::channel::<i32>();
    let handles: Vec<std::thread::JoinHandle<()>> = (0..2).map(|i| {
        let (total, tx) = (Arc::clone(&total), tx.clone());
        std::thread::spawn(move || { *total.lock().unwrap() += i; tx.send(i).unwrap(); })
    }).collect();
    drop(tx);
    for h in handles { h.join().unwrap(); }
    println!("{} {:?}", total.lock().unwrap(), rx.iter().collect::<Vec<i32>>());
    let o: Option<String> = Some("a".to_string());
    println!("{:?} {} {:?}", o, o.clone().unwrap_or_default(), o.as_ref().map(|s| s.len()));
    let f: Box<dyn Fn(i32) -> i32> = Box::new(move |x| x + 1);
    println!("{}", f(1));
}
fn main() { shared(); }
RS

THREADS = <<'RS'
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use std::sync::{Arc, Mutex, RwLock};
fn threads() {
    let count = Arc::new(AtomicUsize::new(0));
    let stop = Arc::new(AtomicBool::new(false));
    let total = Arc::new(Mutex::new(ONE));
    let all = Arc::new(Mutex::new(Vec::<TYPE>::new()));
    let last = Arc::new(RwLock::new(ONE));
    let mut handles = Vec::new();
    for _ in 0..2 {
        let (count, stop, total, all, last) = (count.clone(), Arc::clone(&stop), total.clone(), all.clone(), last.clone());
        handles.push(std::thread::spawn(move || {
            count.fetch_add(1, Ordering::SeqCst);
            stop.store(true, Ordering::Relaxed);
            *total.lock().unwrap() += TWO;
            all.lock().unwrap().push(TWO);
            *last.write().unwrap() = TWO;
            TWO
        }));
    }
    let made: Vec<TYPE> = handles.into_iter().map(|h| h.join().unwrap()).collect();
    println!("{} {} {} {:?}", count.load(Ordering::SeqCst), stop.load(Ordering::Relaxed), *total.lock().unwrap(), made);
    println!("{} {}", all.lock().unwrap().len(), *last.read().unwrap());
}
fn main() { threads(); }
RS

FILES = <<'RS'
use std::io::{BufRead, Read, Write};
fn files() -> std::io::Result<()> {
    let mut line = String::new();
    std::io::stdin().read_line(&mut line)?;
    for l in std::io::stdin().lock().lines() { println!("{}", l?); }
    std::io::stdin().read_to_string(&mut line)?;
    let out = std::io::stdout();
    let mut out = std::io::BufWriter::new(out.lock());
    writeln!(out, "{} {}", line, 1)?;
    out.write_all(b"x")?;
    out.flush()?;
    std::fs::write("a", &line)?;
    println!("{}", std::fs::read_to_string("a")?);
    let mut f = std::fs::File::open("a")?;
    let mut bytes = Vec::new();
    f.read_to_end(&mut bytes)?;
    for l in std::io::BufReader::new(std::fs::File::open("a")?).lines() { println!("{}", l?); }
    Ok(())
}
fn main() { files().expect("files"); }
RS

VALUES = { "u8" => %w[1 2], "i32" => %w[1 2], "u32" => %w[1 2], "i64" => %w[1 2], "u64" => %w[1 2], "usize" => %w[1 2],
           "f64" => %w[1.5 2.5], "char" => %w['a' 'b'], "bool" => %w[true false], "&'static str" => %w["a" "b"],
           "String" => ['String::from("a")', '"b".to_string()'] }.freeze
NUMBERS = %w[i32 u32 i64 u64 usize u8].freeze

programs = { "text" => TEXT, "maps" => MAPS, "shared" => SHARED, "files" => FILES }
VALUES.each { |type, (one, two)| programs["vec_#{type[/\w+\z/]}"] = VECTOR.gsub("TYPE", type).gsub("ONE", one).gsub("TWO", two) }
NUMBERS.each { |type| programs["num_#{type}"] = NUMBER.gsub("TYPE", type) }
%w[i32 u64 usize].each { |type| programs["threads_#{type}"] = THREADS.gsub("TYPE", type).gsub("ONE", "1").gsub("TWO", "2") }

root = File.expand_path("..", __dir__)
jobs = ENV["PARLEVEL"].to_i
jobs = Etc.nprocessors if jobs < 1
failed = []
done = false
Dir.mktmpdir("nfcxx-seed") do |dir|
  build = lambda do |name, source, relink = "0"|
    file = File.join(dir, "#{name}.rs")
    File.write(file, source)
    log = File.join(dir, "#{name}.log")
    ok = system({ "NFCXX_CACHE_WARM" => "0", "NFCXX_RELINK" => relink }, File.join(root, "scripts/mrustc-monomir.sh"),
                "--cache=#{file}.cache", file, "-o", "#{file}.out", "-O", out: log, err: %i[child out])
    failed << "#{name}: #{File.read(log).lines.last}" unless ok
  end
  # The first alone: it makes the image, which the others start from, and the library for the link.
  build.call("first", "fn main() { println!(\"{}\", 1); }\n", nil)
  if failed.empty?
    # (the library is made after the build, which has a directory there as long)
    300.times { Dir["#{dir}/first.rs.cache/mrustc/base/*/"].empty? ? break : sleep(0.1) }
    # The store has a directory of this name for this compiler, translator and options: a mark there says that it was filled.
    version = Dir["#{dir}/first.rs.cache/mrustc/asm/*/"].map { |d| File.basename(d) }.first
    # (the driver's defaults)
    given = ->(name) { ENV[name] unless ENV[name].to_s.empty? }
    std = given["MRUSTC_STD"] || "#{root}/build/mrustc/src/output-1.90.0"
    store = ENV["NFCXX_ASM_SHARED"] || "#{given["NFCXX_MRUSTC_SNAPSHOT_DIR"] || "#{std}/nfcxx-snapshot"}/asm"
    mark = "#{store}/#{version}/seeded-#{Digest::SHA256.file(__FILE__).hexdigest[0, 16]}"
    done = version && !store.empty? && File.file?(mark)
    unless done
      queue = programs.to_a
      lock = Mutex.new
      Array.new([jobs, 4].min) { Thread.new { while (one = lock.synchronize { queue.shift }) do build.call(*one) end } }.each(&:join)
      File.write(mark, "") if failed.empty? && File.directory?(File.dirname(mark))
    end
  end
end
abort "seed-mrustc: #{failed.size} of #{programs.size + 1} programs were not built\n#{failed.join}" unless failed.empty?
puts "seed-mrustc: the library's functions of #{programs.size} programs are compiled#{" already" if done}"
