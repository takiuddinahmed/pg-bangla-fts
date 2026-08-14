// pg_bangla_fts differential oracle.
//
// Dumps EVERY stage of Lucene's Bengali pipeline separately, not just the
// assembled BengaliAnalyzer. Dumping only the analyzer would tell us what it
// produces but not the order it produced it in, and stage order changes
// observable output - so it must be measured, not assumed.
//
// Offsets and position increments are captured deliberately. Lucene and
// PostgreSQL can disagree on positional gaps around removed stopwords even when
// the surviving terms are byte-identical, so "same terms" is an insufficient
// definition of compatibility.
//
// Output grammar:
//   META|<key>|<value>
//   LUC|<stage>|<case_id>|<ordinal>|<term>|<startOffset>|<endOffset>|<posIncr>

import org.apache.lucene.analysis.Analyzer;
import org.apache.lucene.analysis.TokenStream;
import org.apache.lucene.analysis.Tokenizer;
import org.apache.lucene.analysis.LowerCaseFilter;
import org.apache.lucene.analysis.bn.BengaliAnalyzer;
import org.apache.lucene.analysis.bn.BengaliNormalizationFilter;
import org.apache.lucene.analysis.bn.BengaliStemFilter;
import org.apache.lucene.analysis.in.IndicNormalizationFilter;
import org.apache.lucene.analysis.standard.StandardTokenizer;
import org.apache.lucene.analysis.tokenattributes.CharTermAttribute;
import org.apache.lucene.analysis.tokenattributes.OffsetAttribute;
import org.apache.lucene.analysis.tokenattributes.PositionIncrementAttribute;

import java.io.StringReader;

public class Analyze {

  // Case ids match test/matrix/probe.sql wherever the input is the same, so the
  // Lucene oracle and the PostgreSQL matrix can be compared row for row.
  static final String[][] CASES = {
    // --- stage-order discriminators -------------------------------------
    // থেকে IS a Lucene stopword AND ends in কে, a 2-char stemmer suffix.
    //   empty output  => stopwords are removed BEFORE stemming
    //   outputs থে    => stemming runs FIRST and the stemmed form escapes the
    //                    stopword check
    {"stopword_thekhe",  "থেকে"},
    // আমাদের is a stopword ending in ের. Same discriminator, second opinion.
    {"stopword_amader",  "আমাদের"},
    // Control: a stopword with no strippable suffix. Must vanish either way.
    {"stopword_plain",   "এই"},
    // Control: a NON-stopword that stems, to prove stemming happens at all.
    {"nonstop_stemmed",  "বাংলাদেশের"},

    // --- Khio typo probe (U+09B7 ssa vs U+09BF i-kar) -------------------
    {"khio_real",   "\u0995\u09CD\u09B7"},          // ক্ষ  ka+hoshonto+SSA - what the comment says
    {"khio_literal","\u0995\u09CD\u09BF"},          // ক্ি  ka+hoshonto+I-KAR - what the code tests
    {"khio_word",   "\u0995\u09CD\u09B7\u09AE\u09BE"}, // ক্ষমা (forgiveness)
    {"jaPhala_k1", "\u09CD\u09AF\u0983"},   // ্যঃ  Ja Phala rewind at index 1
    {"visarga_grow","\u0983\uD83D\uDE00"},  // ঃ😀  Visarga gemination byte growth
    {"visarga_chandra", "\u0983\u0981"},      // ঃঁ visarga gemination then chandrabindu
    // --- normalization cases --------------------------------------------
    {"zwj_rya",          "র‍্যাব"},
    {"zwnj_pair",        "ক‌খ"},
    {"nukta_decomp",     "বড়"},      // ব + ড + U+09BC  (decomposed)
    {"nukta_precomp",    "বড়"},       // ব + U+09DC      (precomposed)
    {"bn_digits",        "১২৩"},
    {"chandrabindu",     "চাঁদ"},
    {"plain_bangla",     "আমার"},
    {"two_words",        "আমার বাংলা"},
    // Positional gap probe: stopword between two content words. Whatever
    // Lucene does to the position increment here is what our dictionary must
    // agree with for phrase queries to behave the same.
    {"gap_probe",        "আমার এই বাংলা"},
  };

  static void dump(String stage, String id, TokenStream ts) throws Exception {
    CharTermAttribute term = ts.addAttribute(CharTermAttribute.class);
    OffsetAttribute off = ts.addAttribute(OffsetAttribute.class);
    PositionIncrementAttribute pos = ts.addAttribute(PositionIncrementAttribute.class);
    ts.reset();
    int ord = 0;
    boolean any = false;
    while (ts.incrementToken()) {
      any = true;
      System.out.printf("LUC|%s|%s|%d|%s|%d|%d|%d%n",
          stage, id, ord++, term.toString(),
          off.startOffset(), off.endOffset(), pos.getPositionIncrement());
    }
    // An empty stream is itself a result - for a stopword it is THE result.
    // Emitting nothing would be indistinguishable from a harness failure.
    if (!any) {
      System.out.printf("LUC|%s|%s|-|<EMPTY>|-|-|-%n", stage, id);
    }
    ts.end();
    ts.close();
  }

  static Tokenizer tok(String txt) {
    Tokenizer t = new StandardTokenizer();
    t.setReader(new StringReader(txt));
    return t;
  }

  public static void main(String[] args) throws Exception {
    System.out.println("META|lucene_version|" + org.apache.lucene.util.Version.LATEST);
    System.out.println("META|java_version|" + System.getProperty("java.version"));

    for (String[] c : CASES) {
      String id = c[0], txt = c[1];

      // Each stage in isolation, so the assembled order can be VERIFIED
      // against the parts rather than inferred from the whole.
      dump("1_tokenizer", id, tok(txt));
      dump("2_lowercase", id, new LowerCaseFilter(tok(txt)));
      dump("3_indicnorm", id, new IndicNormalizationFilter(new LowerCaseFilter(tok(txt))));
      dump("4_bnnorm",    id, new BengaliNormalizationFilter(
                                new IndicNormalizationFilter(new LowerCaseFilter(tok(txt)))));
      dump("5_bnstem",    id, new BengaliStemFilter(
                                new BengaliNormalizationFilter(
                                  new IndicNormalizationFilter(new LowerCaseFilter(tok(txt))))));

      // The assembled analyzer - the thing our C port must actually match.
      try (Analyzer a = new BengaliAnalyzer()) {
        dump("6_analyzer", id, a.tokenStream("f", txt));
      }
    }
  }
}
