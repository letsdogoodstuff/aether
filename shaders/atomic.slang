// Helpers for words that many threads write at once.
module atomic;

// Puts `value`, which is not 0, into a word that holds 0. Returns what the word holds then: `value`, or what another thread had
// put there before. 0 if every try failed, which only says that nothing is known: the caller must not go on as if it had the word.
//
// Metal only has a weak compare-exchange, which may fail without a reason. Slang calls it once and returns the old value, so such
// a failure returns 0 and looks like success. Only another value than 0 proves something, so this goes on until it sees one: once
// an exchange was made, the next one finds `value`. That costs one exchange more per word that was filled. Reading the word
// instead would not do, since a plain read need not see what atomics have written.
public uint fill_empty(RWStructuredBuffer<uint> words, uint at, uint value)
{
    uint held = 0;
    for (uint i = 0; i < 4096 && held == 0; ++i) InterlockedCompareExchange(words[at], 0, value, held);  // an end, or a fault would hang the GPU
    return held;
}
