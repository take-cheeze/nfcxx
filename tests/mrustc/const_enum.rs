// Explicit and inferred const parameters on enum variant constructors.
enum Chunk<const N: usize> {
    Data([u8; N]),
    Empty,
}

impl<const N: usize> Chunk<N> {
    fn len(self) -> usize {
        match self {
            Chunk::Data(bytes) => bytes.len(),
            Chunk::Empty => 0,
        }
    }
}

fn main() {
    let inferred: Chunk<2> = Chunk::Data([7, 8]);
    let explicit = Chunk::<3>::Data([1, 2, 3]);
    println!("{} {} {}", inferred.len(), explicit.len(), Chunk::<4>::Empty.len());
}
