/* Reverse regular expression engine that calculates strings matching a given regex.
   See below "RegEx-Solution-Generator\n" for the help or call it with --help.
*/
#include <iostream>
#include <string>
#include <vector>
#include <map>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cctype>
#include <cassert>
#include <stdexcept>
#include <cstring>
#include <random>
#include <chrono>
using namespace std;

#define likely(x)       __builtin_expect(!!(x), 1)
#define unlikely(x)     __builtin_expect(!!(x), 0)


map<char, string> characterClasses;
string ALL_CHARACTERS = "-0-9A-Za-z_+*/=<>()[]{}!.,;:$%\"'#~&\\\\|@^?";
bool printProgress = false;
mt19937 rng; //for --choose-randomized, seeded in main

//collects the output and writes it in large blocks (much faster than one printf per line)
class OutputBuffer {
	char buf[1 << 20];
	size_t used = 0;
public:
	void write(const char* s, size_t n) {
		if (unlikely(used + n > sizeof(buf))) {
			flush();
			if (n > sizeof(buf)) { fwrite(s, 1, n, stdout); return; }
		}
		memcpy(buf + used, s, n);
		used += n;
	}
	void flush() {
		fwrite(buf, 1, used, stdout);
		fflush(stdout);
		used = 0;
	}
	~OutputBuffer() { flush(); }
} output;

enum BlockType {CBT_FIXED, CBT_CHOOSE, CBT_BACKTRACK_START, CBT_BACKTRACK_END, CBT_BACKTRACK};
struct CharBlock {
	//set on init
	BlockType type;
	string slowData;
	int backtrack;
};
using BlockString = vector<CharBlock>;
using BlockStringList = vector<BlockString>;

//================Generic helpers================
//true if v contains x
template<class T> bool contains(const vector<T>& v, const T& x) { return find(v.begin(), v.end(), x) != v.end(); }
//true if s contains c
inline bool contains(const string& s, char c) { return s.find(c) != string::npos; }
//true if m has the key k
template<class K, class V> bool contains(const map<K, V>& m, const K& k) { return m.count(k) > 0; }
//value of key k in m, or a default-constructed value if k is missing (like QMap::value)
template<class M, class K>
typename M::mapped_type mapGetOrDefault(const M& m, const K& k) {
	auto it = m.find(k);
	return it != m.end() ? it->second : typename M::mapped_type();
}
//removes and returns the last element
template<class T> T takeLast(vector<T>& v) {
	T r = move(v.back());
	v.pop_back();
	return r;
}
//removes the element at index i
template<class T> inline void removeAt(vector<T>& v, int i) { v.erase(v.begin() + i); }
//appends all elements of src to dst
template<class T> inline void appendAll(vector<T>& dst, const vector<T>& src) { dst.insert(dst.end(), src.begin(), src.end()); }
//a followed by b
template<class T>
vector<T> concat(const vector<T>& a, const vector<T>& b) {
	vector<T> r;
	r.reserve(a.size() + b.size());
	appendAll(r, a);
	appendAll(r, b);
	return r;
}
//a*b, or INT64_MAX if that overflows
inline int64_t saturatedMul(int64_t a, int64_t b) { int64_t r; return __builtin_mul_overflow(a, b, &r) ? INT64_MAX : r; }
//a+b, or INT64_MAX if that overflows
inline int64_t saturatedAdd(int64_t a, int64_t b) { int64_t r; return __builtin_add_overflow(a, b, &r) ? INT64_MAX : r; }
//s as int, throws if s is not exactly a number
int toInt(const string& s) {
	size_t end = 0;
	int r = 0;
	try { r = stoi(s, &end); } catch (const exception&) {}
	if (end == 0 || end != s.size()) throw runtime_error("not a number: \"" + s + "\"");
	return r;
}
//s without repeated characters, keeping the first occurrence
string withoutDuplicates(const string& s) {
	string r;
	for (char c: s)
		if (!contains(r, c)) r += c;
	return r;
}
//splits s at every sep (like QString::split, "" gives {""})
vector<string> split(const string& s, char sep) {
	vector<string> r{""};
	for (char c: s)
		if (c == sep) r.push_back("");
		else r.back() += c;
	return r;
}

//================Program================

int randUntil(int until){
	return (uint64_t(rng()) * until) >> 32; //faster than rng() % until, the bias is negligible for until << 2^32
}

int hexToInt(const char c){
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return 10 + c - 'a';
  if (c >= 'A' && c <= 'F') return 10 + c - 'A';
  throw runtime_error("invalid hex digit");
}
//the character given by the two hex digits after position i in s
char hexCharacter(const string& s, int i){
	if (i+2 >= (int)s.size()) throw runtime_error("incomplete \\x escape");
	return (hexToInt(s[i+1]) << 4) + hexToInt(s[i+2]);
}

//true for the blocks marking start or end of a bracket
inline bool isBracket(const CharBlock& b) { return b.type == CBT_BACKTRACK_START || b.type == CBT_BACKTRACK_END; }

//shift the start/end points after pos, after one block at pos was removed
void removePoint(int pos, vector<int>& starts, vector<int>& ends){
	for (vector<int>* points: {&starts, &ends})
		for (int& p: *points)
			if (p > pos)
				p--;
}
//shift the start/end points after pos, after len blocks were inserted at pos
void insertPoint(int pos, int len, vector<int>& starts, vector<int>& ends){
	if (len == 0) return;
	for (vector<int>* points: {&starts, &ends})
		for (int& p: *points)
			if (p > pos)
				p+=len;
}
//remove the block at pos and update the start/end points
void removeBlock(BlockString& str, int pos, vector<int>& starts, vector<int>& ends){
	removePoint(pos, starts, ends);
	removeAt(str, pos);
}
//if str[j] is an unprocessed reference, copy it until there is one reference per character of the referenced bracket
void expandReference(BlockString& str, int j, vector<int>& starts, vector<int>& ends){
	if (str[j].type != CBT_BACKTRACK || str[j].backtrack < 0) return;
	int l = ends[str[j].backtrack] - starts[str[j].backtrack];
	if (l==0) removeBlock(str, j, starts, ends);
	else {
		insertPoint(j, l-1, starts, ends);
		str[j].backtrack = - str[j].backtrack - 1; //invert backtrack id to mark processed references
		str.insert(str.begin() + j, l-1, CharBlock(str[j]));
	}
}

//Replace all backtrack references to bracket pairs by references to one certain character
BlockString purifyBacktracking(const BlockString& strin){
	//--Remove all ids of brackets not referenced by references--
	BlockString str = strin;
	vector<int> accessedMatches;
	for (int i=str.size()-1;i >= 0;i--)
		if (str[i].type == CBT_BACKTRACK && !contains(accessedMatches, str[i].backtrack))
			accessedMatches.push_back(str[i].backtrack);
	if (accessedMatches.empty()) {
		for (int i=str.size()-1;i >= 0;i--)
			if (isBracket(str[i]))
				removeAt(str, i);
		return str; //optimized case, no back tracking used
	}
	for (int i=str.size()-1;i>=0;i--)
		if (isBracket(str[i]) && !contains(accessedMatches, str[i].backtrack))
			removeAt(str, i);
	//--map remaining ids to [0,n]--
	map<int, int> btMap;
	for (int i: accessedMatches)
		btMap.insert({i, (int)btMap.size()});
	//--calculate string intervals--
	vector<int> btStart(accessedMatches.size(), -1), btEnd(accessedMatches.size(), -1);
	for (int i=str.size()-1;i>=0;i--)
		if (isBracket(str[i])) {
			int rid = mapGetOrDefault(btMap, str[i].backtrack);
			if (str[i].type == CBT_BACKTRACK_START && btStart[rid] == -1 )
				btStart[rid] = i;
			else if (btEnd[rid] == -1)
				btEnd[rid] = i;
		}

	if (contains(btStart, -1)) throw runtime_error("invalid backtrack index (match bracket not opened)");
	if (contains(btEnd, -1)) throw runtime_error("invalid backtrack index (match bracket not closed)");
	//remove now useless bracket-ids
	for (int i=str.size()-1;i>=0;i--)
		if (isBracket(str[i]))
			removeBlock(str, i, btStart, btEnd);
	//--expand all \i backtrack references to the size of the i-th match--
	//remap
	for (CharBlock& b: str)
		if (b.type == CBT_BACKTRACK)
			b.backtrack = mapGetOrDefault(btMap, b.backtrack);
	vector<bool> done(accessedMatches.size());
	//topological sort
	//if a bracket referenced by a backtracking reference contains another reference, latter reference must be expaned first
	for (int i=0;i<(int)accessedMatches.size();i++) {
		if (done[i]) continue;
		vector<int> stack{i};
		vector<int> processing;
		while (!stack.empty()) {
			int c = stack.back();
			done[c] = true;
			processing.push_back(c);
			vector<int> higherPrio;
			for (int j=btStart[c]; j < btEnd[c]; j++)
				if (str[j].type == CBT_BACKTRACK && str[j].backtrack >= 0)
					if (!contains(higherPrio, str[j].backtrack) && !done[str[j].backtrack]) {
						if (contains(processing, str[j].backtrack)) throw runtime_error("Recursive backtrack reference");
						higherPrio.push_back(str[j].backtrack);
					}
			if (!higherPrio.empty()) {
				for (int j: higherPrio) stack.push_back(j); //appendAll here triggers a false GCC 13 -Wstringop-overflow warning
			} else {
				stack.pop_back();
				processing.pop_back();
				//copy reference until we have one reference per character
				for (int j=btEnd[c]-1; j >= btStart[c]; j--)
					expandReference(str, j, btStart, btEnd);
			}
		}
	}

	//copy reference until we have one reference per character (for references not in brackets)
	for (int j=str.size()-1; j >= 0; j--)
		expandReference(str, j, btStart, btEnd);


	//now all backtrack references have the right length => replace backtrack by character index
	for (int i=0; i<(int)str.size(); i++)
		if (str[i].type == CBT_BACKTRACK) {
			assert(str[i].backtrack < 0); //already processed
			int bt = -str[i].backtrack - 1;
			int l = btEnd[bt] - btStart[bt];
			for (int j=0;j<l;j++, i++) {
				assert(-str[i].backtrack - 1 == bt);
				str[i].backtrack = btStart[bt]+j;
			}
			i--;
		}

	//remove reference chains
	for (CharBlock& b: str)
		if (b.type == CBT_BACKTRACK) {
			vector<int> cycleKill;
			int j = b.backtrack;
			while (str[j].type == CBT_BACKTRACK) {
				assert(!contains(cycleKill, j));
				cycleKill.push_back(j);
				j = str[j].backtrack;
			}
			b.backtrack = j;
		}

	return str;
}

int64_t countPossibilities(const BlockString& blocks) {
	int64_t totalPos = 1;
	for (const CharBlock& b: blocks)
		if (b.type == CBT_CHOOSE)
			totalPos = saturatedMul(totalPos, b.slowData.size());
	return totalPos;
}

//takes a simplified like (\[.*\]|.)* and prints all possibilities to choose characters in the character sets
//(this will generate thousand-millions of equal-length words)
void printPossibilities(const BlockString& blocks, bool randomized, int64_t maxLines, int64_t startTotalPos, int64_t combinedTotalPos){
	struct Choice { const char* chars; int len, pos, chosen; }; //a character set and the character currently chosen from it
	struct Reference { int pos, source; }; //word[pos] is a copy of word[source]
	string word(blocks.size()+1, '\n');
	vector<Choice> choices;
	vector<Reference> refs;
	for (int i=0;i<(int)blocks.size();i++){
		const CharBlock& b = blocks[i];
		switch (b.type){
		case CBT_FIXED: case CBT_CHOOSE:
			assert(!b.slowData.empty());
			if (b.type == CBT_FIXED) assert(b.slowData.size()==1);
			word[i] = b.slowData[0];
			if (b.type == CBT_CHOOSE) choices.push_back({b.slowData.data(), (int)b.slowData.size(), i, 0});
			break;
		case CBT_BACKTRACK:
			refs.push_back({i, b.backtrack});
			break;
		default: assert(false);
		}
	}
	//copies the referenced characters and prints the word
	auto printWord = [&]() {
		for (const Reference& ref: refs)
			word[ref.pos] = word[ref.source];
		output.write(word.data(), word.size());
	};
	if (choices.empty()) {
		printWord();
		return;
	}

	int64_t totalPos = maxLines > 0 ? maxLines : countPossibilities(blocks);
	int64_t progressNext = printProgress?totalPos / 10:totalPos;
	auto percent = [](int64_t a, int64_t b) { return int(100.0 * a / b); };
	auto printProgressLine = [&](int64_t r, const char* gap) {
		cerr << "      Progress: " << r << "/" << totalPos << " (" << percent(r, totalPos) << "%)" << gap
		     << r + startTotalPos << "/" << combinedTotalPos << " (" << percent(r + startTotalPos, combinedTotalPos) << "%)\n";
	};

	if (!randomized) {
		int64_t r = 0;
		if (printProgress) printProgressLine(r, "    ");
		//count through all choices like an odometer, the first set changes fastest
		Choice& first = choices[0];
		while (true) {
			for (int k=0; k<first.len; k++) {
				word[first.pos] = first.chars[k];
				printWord();
				r++;
				if (unlikely(r>=progressNext)) {
					if (printProgress) {
						printProgressLine(r, "  ");
						progressNext = min(totalPos, progressNext + totalPos/10);
					}
					if (maxLines > 0 && r>=maxLines) return;
				}
			}
			//carry to the next sets
			int i=1;
			for (; i<(int)choices.size() && ++choices[i].chosen == choices[i].len; i++) {
				choices[i].chosen = 0;
				word[choices[i].pos] = choices[i].chars[0];
			}
			if (i == (int)choices.size()) break;
			word[choices[i].pos] = choices[i].chars[choices[i].chosen];
		}
	} else {
		for (int64_t r=0;r<totalPos;r++) {
			for (const Choice& c: choices)
				word[c.pos] = c.chars[randUntil(c.len)];
			printWord();
		}
	}
}

void printExpanded(const BlockString& bs, FILE* out = stdout) {
	output.flush();
	bool bt = false;
	for (const CharBlock& cb: bs)
		if (cb.type == CBT_BACKTRACK)
			bt = true;
	const char * bo = bt?"(":"";
	const char * bc = bt?")":"";
	for (const CharBlock& cb: bs)
		if (cb.type == CBT_FIXED)
			fprintf(out,"%s%c%s", bo, cb.slowData[0], bc);
		else if (cb.type == CBT_CHOOSE) {
			string escaped;
			for (char c: cb.slowData) {
				if (c == '\\' || c == '[' || c == ']') escaped += '\\';
				escaped += c;
			}
			fprintf(out,"%s[%s]%s", bo, escaped.c_str(), bc);
		} else if (cb.type == CBT_BACKTRACK)
			fprintf(out,"%s\\%i%s", bo, cb.backtrack+1, bc);
	fprintf(out,"\n");
}

//expands a simplified [...] range to a list of all character matched by it
//(simplified: no ^, no \, but -; not actually used for the ranges in an input regex but to define \d=[...])
string convertRange(const string& temp){
	string res;
	for (int j=0;j<(int)temp.size();j++)
		if (temp[j] != '-' || j==0) res += temp[j];
		else {
			j++;
			while (res.back() < temp[j])
				res += char(res.back() + 1);
		}
	return res;
}

//removes all chars in charset from the char universe
string invertCharset(const string& charset){
	string t = convertRange(ALL_CHARACTERS);
	for (char c: charset) t.erase(remove(t.begin(), t.end(), c), t.end());
	return t;
}

string decodeEscape(const string& range, int& i){
	assert(range[i] == '\\');
	if (range[++i] == 'x') {
		char c = hexCharacter(range, i);
		i+=2;
		return {c};
	} else {
		if (!contains(characterClasses, range[i])) throw runtime_error(string("unknown escape in character set: \\") + range[i]);
		return convertRange(mapGetOrDefault(characterClasses, range[i])); //nested character class
	}
}

//creates a block for a [..] range
CharBlock createBlock(const string& range, bool caseInsensitive){
	if (range.empty()) throw runtime_error("empty character set");
	CharBlock cb{};
	if (range.size()==1) {
		cb.type = CBT_FIXED;
		cb.slowData = range;
	} else {
		cb.type = CBT_CHOOSE;
		bool invert = range[0] == '^';
		for (int i=(invert?1:0);i<(int)range.size();i++) {
			if (range[i] == '\\') cb.slowData += decodeEscape(range, i);
			else if (range[i] != '-' || i == 0 || i+1 == (int)range.size()) cb.slowData += range[i]; //- at start or end is literal
			else {
				i++;
				unsigned char lookAhead = range[i];
				string temp;
				if (lookAhead == '\\') {
					temp=decodeEscape(range, i);
					lookAhead = temp[0];
					temp.erase(0,1);
				}
				while ((unsigned char)(cb.slowData.back()) < lookAhead)
					cb.slowData += char(cb.slowData.back() + 1);
				cb.slowData += temp;
			}
		}

		if (invert)
			cb.slowData = invertCharset(cb.slowData);
		cb.slowData = withoutDuplicates(cb.slowData); //e.g. [aa], or \\ twice in inverted sets
		if (cb.slowData.empty()) throw runtime_error("character set matches nothing: [" + range + "]");
	}
	if (caseInsensitive) {
		for (int i=0;i<(int)cb.slowData.size();i++) {
			char c = cb.slowData[i];
			char other = islower(c) ? toupper(c) : isupper(c) ? tolower(c) : c;
			if (other != c && !contains(cb.slowData, other)) cb.slowData += other;
		}
		if (cb.slowData.size()>1)
			cb.type = CBT_CHOOSE;
	}
	return cb;
}



//add all strings from lists[-1] to list[-2], repeated between minRep and maxRep times; reduces list.size by 2 and increase by maxRep-minRep+1
void multiplyLists(vector<BlockStringList>& lists, int minRep = 1, int maxRep = 1){
	if (lists.size() == 1) return;

	BlockStringList repeat = takeLast(lists);
	BlockStringList old = takeLast(lists);
	BlockStringList result;
	if (minRep == 0) result = old;
	for (int r = 1; r <= maxRep;r++) {
		BlockStringList nev;
		for (const BlockString& o: old)
			for (const BlockString& rep: repeat)
				nev.push_back(concat(o, rep));
		if (r >= minRep)
			appendAll(result, nev);
		old = move(nev);
	}
	lists.push_back(result);
}

void concatLists(vector<BlockStringList>& lists, bool merged) {
	if (!merged) multiplyLists(lists);
	BlockStringList enums = takeLast(lists);
	appendAll(lists.back(), enums);
}

//multiplies the pending list into the stack if needed, then pushes a new list containing only s
void addString(vector<BlockStringList>& lists, bool& merged, const BlockString& s) {
	if (!merged) multiplyLists(lists);
	lists.push_back({s});
	merged = false;
}

//appends cb to every string in list
void appendToAll(BlockStringList& list, const CharBlock& cb) {
	for (BlockString& s: list)
		s.push_back(cb);
}

/*
  Regex-Match Generator

  It processes a given regex in three steps:
  1. Expand all ? {} + * | operators
     This create a few new regex each matching strings of fixed length
  2. Expand all backtracking operators
     Afterwards each character in the string is either a link to another
     or a character set
  3. Expand all character sets

*/

int main(int argc, char* argv[])
{
	try{
	//============Parameters (above are some more)===========
	int INFINITY_PLUS = 5;
	int INFINITY_STAR = 5;

	bool expandOnly = false;
	int maxExpandLines = -1, maxLength = 0;
	bool truncateLonger = false;
	bool chooseRandomized = false;
	int seed = chrono::system_clock::now().time_since_epoch().count() & 0x7fffffff; //positive, so it can be passed to --seed

	//character classes and escapes
	characterClasses = {{'d', "0-9"}, {'w', "0-9a-zA-Z_"}, {'s', " \t\n\r"},
	                    {'[', "["}, {']', "]"}, {'^', "^"}, {'\\', "\\"}};

	map<char, string> escapes = characterClasses;
	characterClasses['-'] = "-";
	escapes.insert({{'{', "{"}, {'}', "}"}, {'(', "("}, {')', ")"},
	                {'+', "+"}, {'*', "*"}, {'?', "?"}, {'.', "."}, {'$', "$"}, {'|', "|"},
	                {'n', "\n"}, {'r', "\r"}, {'t', "\t"}, {'a', "\x07"}, {'e', "\x1B"}, {'f', "\x0C"}, {'v', "\x0B"},
	                {'b', ""}, {'B', ""}, //word separator (ignored)
	                {'A', ""}, {'Z', ""}, {'z', ""}}); //marker (ignored)

	for (int i = 1; i<argc;i++) {
		string arg = argv[i];
		if (arg.compare(0, 2, "--") == 0) arg = arg.substr(1);
		auto nextArg = [&]() { if (++i >= argc) throw runtime_error("missing option value"); return string(argv[i]); };
		if (arg == "-inf" || arg == "-infinity") INFINITY_PLUS = INFINITY_STAR = toInt(nextArg());
		else if (arg=="-all") ALL_CHARACTERS = nextArg();
		else if (arg=="-words") escapes['w'] = characterClasses['w'] = nextArg();
		else if (arg=="-digits") escapes['d'] = characterClasses['d'] = nextArg();
		else if (arg=="-reduce-to-charsets") expandOnly = true;
		else if (arg=="-choose-randomized") chooseRandomized = true;
		else if (arg=="-max-expand-lines") maxExpandLines = toInt(nextArg());
		else if (arg=="-seed") seed = toInt(nextArg());
		else if (arg=="-progress") printProgress = true;
		else if (arg=="-max-length") maxLength = toInt(nextArg());
		else if (arg=="-max-length-action") {
			string action = nextArg();
			transform(action.begin(), action.end(), action.begin(), ::tolower);
			truncateLonger = action == "truncate";
		} else  {
			fputs("RegEx-Solution-Generator\n"
			      "This program generates to a list of simple regexs all strings matching these regex\n"
			      "The syntax is pretty general, the allowed expressions are:\n"
			      "  [character set]\n"
			      "  {min, max}\n"
			      "  ?     equivalent to {0,1}\n"
			      "  +     equivalent to {1,INF} = {1,5}\n"
			      "  *     equivalent to {0,INF} = {0,5}\n"
			      "  .     equivalent to [ALL] = [0-9A-Za-z_+-...]\n"
			      "  \\x    escaped x (e.g. \\$) or character class (e.g. \\d) \n"
			      "  \\i    backtrack to match i\n"
			      "  (?i)  Active case insensitiveness\n"
			      "  (?-i) Disable case insensitiveness\n"
			      "INF is defined as 5, because no program can generate an infinite number of strings.\n"
			      "(actually it could print an infinite number of strings to stdout, but quantifiers are expanded before printing in the current implementation)\n"
			      "If you use nested optional brackets like (()?)? you may get duplicated strings.\n"
			      "Program options:\n"
			      "  --inf \"replacement of infinity\"\n"
			      "  --all \"character range of .\"\n"
			      "  --words \"character range of \\w\"\n"
			      "  --digits \"character range of \\d\"\n"
			      "  --reduce-to-charsets\tGenerate a set of regex limited to charsets that match the same strings as the original regex\n"
			      "  --choose-randomized\tDon't print all possible matches in a systematic way, but choose random ones\n"
			      "  --seed \"number\"\tRandom seed for --choose-randomized (default: current time)\n"
			      "  --max-expand-lines \"max matches printed foreach charset regex\"\n"
			      "  --progress\tPrint progress to stderr\n"
			      "  --max-length \"characters\"\tMaximal length\n"
			      "  --max-length-action \"ignore|truncate\"\tIgnore (def) or truncate longer words\n", stdout);
			return 0;
		}
	}

	//inverted classes \D \W \S
	for (char c: {'d', 'w', 's'})
		escapes[toupper(c)] = characterClasses[toupper(c)] = invertCharset(convertRange(characterClasses[c]));


	//========================Actual RegExp Processing=======================
	rng.seed(seed);
	if (printProgress && chooseRandomized) cerr << "Random seed: " << seed << "\n";

	int loopCount = 0;
	bool failed = false;
	string cur;
	while (getline(cin, cur)) try {
		if (!cur.empty() && cur.back() == '\r') cur.pop_back();

		bool merged = true;
		bool caseInsensitive = false;
		int nestingLevel = 0;
		vector<int> nestedBrackets;
		loopCount++;
		if (printProgress) cerr << "Processing regex " << loopCount << ": " << cur << "\n";
		//Stack of (block-)stringlists
		//Each stringlist contains all possible block match for a subterm of the regex (brackets or enums)
		//Everything except charsets is expanded
		//Lists can be added => Append all strings of list[-2] to list[-1]
		//And multiplied => Replace list[-2] by all concatenated pairs of list[-1] and list[-2]
		//Only | causes addition, everything else causes multiplication
		//The stack will look like this: (+list) (*list) (+list) (*list) ... (+list) (*list) (temporary list)
		vector<BlockStringList> lists{BlockStringList{}, BlockStringList{BlockString{}}};
		bool quantified = false; //previous token was a quantifier

		for (int i=0;i<(int)cur.size();i++){
			bool afterQuantifier = quantified;
			quantified = false;
			switch (cur[i]) {
			case '^': case '$': break; //ignore start/end marker. (we always assume that they are there anyways)
			case '[':{
				int n = i;
				for (; cur[n] != ']'; n++) {
					if (cur[n] == '\\') n++;
					if (n >= (int)cur.size()) throw runtime_error("missing ]");
				}
				string sub = cur.substr(i+1,n-1-i);
				i = n;
				addString(lists, merged, {createBlock(sub, caseInsensitive)});
				break;
			}
			case '\\':{
				if (!merged) multiplyLists(lists);
				merged = true;
				if (++i >= (int)cur.size()) throw runtime_error("missing character after \\");
				if (cur[i] == 'x') {
					addString(lists, merged, {createBlock({hexCharacter(cur, i)}, caseInsensitive)});
					i+=2;
				} else if (isdigit(cur[i])){
					int bt = cur[i] - '0';
					if (i+1 < (int)cur.size() && isdigit(cur[i+1])){
						bt*=10;
						bt += cur[i+1] - '0';
						i++;
					}
					addString(lists, merged, {CharBlock{CBT_BACKTRACK, {}, bt}});
				} else if (cur[i] == 'Q') { //  \Q ... \E literal quotation
					if (cur.find("\\E", i) == string::npos) throw runtime_error("missing \\E");
					BlockString temp;
					for (i++; cur[i] != '\\' || cur[i+1] != 'E'; i++)
						temp.push_back(createBlock({cur[i]}, caseInsensitive));
					i++;
					addString(lists, merged, temp);
				} else {
					if (!contains(escapes, cur[i])) throw runtime_error(string("unknown escape: \\") + cur[i]);
					string sub = mapGetOrDefault(escapes, cur[i]);
					if (!sub.empty())
						addString(lists, merged, {createBlock(sub, caseInsensitive)});
				}
				break;
			}
			case '.':
				addString(lists, merged, {createBlock(ALL_CHARACTERS, false)});
				break;
			case '?':
				if (afterQuantifier) break; //ignore lazy
				if (merged) throw runtime_error("nothing to repeat before ?");
				multiplyLists(lists, 0, 1);
				merged = true;
				quantified = true;
				break;
			case '{': {
				if (merged) throw runtime_error("nothing to repeat before {");
				int n = cur.find('}',i);
				if (n < 0) throw runtime_error("missing }");
				string sub = cur.substr(i+1,n-1-i);
				vector<string> temp = split(sub, ',');
				i = n;
				if (temp.size() > 2) throw runtime_error("invalid {min,max}: {" + sub + "}");
				multiplyLists(lists, temp.front().empty() ? 0 : toInt(temp.front()), temp.back().empty() ? INFINITY_STAR : toInt(temp.back()));
				merged = true;
				quantified = true;
				break;
			}
			case '+':
				if (afterQuantifier) break; //ignore possessive
				if (merged) throw runtime_error("nothing to repeat before +");
				multiplyLists(lists, 1, INFINITY_PLUS);
				merged = true;
				quantified = true;
				break;
			case '*':
				if (afterQuantifier) break; //ignore possessive
				if (merged) throw runtime_error("nothing to repeat before *");
				multiplyLists(lists, 0, INFINITY_STAR);
				merged = true;
				quantified = true;
				break;
			case '(': if (cur[i+1] == '?') {
					//special command
					i+=2;
					if (cur[i] == '#') ; //comment
					else if (cur[i] == 'i') caseInsensitive = true;
					else if (cur[i] == '-' && cur[i+1] == 'i') caseInsensitive = false;
					else throw runtime_error("Unknown special (? bracket command");
					i = cur.find(')', i);
					if (i < 0) throw runtime_error("missing )");
				} else {
					if (!merged) multiplyLists(lists);
					nestingLevel++;
					lists.push_back({});
					lists.push_back({BlockString{CharBlock{CBT_BACKTRACK_START, {}, nestingLevel}}});
					nestedBrackets.push_back(nestingLevel);
					merged = true;
				}
				break;
			case ')':
				if (nestedBrackets.empty()) throw runtime_error("missing (");
				concatLists(lists, merged);
				appendToAll(lists.back(), {CBT_BACKTRACK_END, {}, takeLast(nestedBrackets)});
				merged = false;
				break;
			case '|':
				concatLists(lists, merged);
				if (!nestedBrackets.empty()) {
					appendToAll(lists.back(), {CBT_BACKTRACK_END, {}, nestedBrackets.back()});
					lists.push_back({BlockString{CharBlock{CBT_BACKTRACK_START, {}, nestedBrackets.back()}}});
				} else lists.push_back({BlockString{}});
				merged = true;
				break;
			default:
				addString(lists, merged, {createBlock({cur[i]}, caseInsensitive)});
			}
		}

		if (!nestedBrackets.empty()) throw runtime_error("missing )");
		concatLists(lists,merged);

		vector<BlockString> rbs;
		int64_t totalPos = 0, curPos = 0;
		for (const BlockString& s: lists.front()) {
			BlockString bs = purifyBacktracking(s);
			if (maxLength > 0 && (int)bs.size() > maxLength) {
				if (!truncateLonger) continue;
				else bs.resize(maxLength);
			}
			rbs.push_back(bs);
			totalPos = saturatedAdd(totalPos, countPossibilities(bs));
		}
		for (int i=0;i<(int)rbs.size();i++) {
			BlockString& bs = rbs[i];
			if (!expandOnly) {
				if (printProgress) {
					cerr << "    Printing subregex " << i+1 << "/" << rbs.size() << " of " << loopCount << ":" << cur << "\n";
					printExpanded(bs,stderr);
				}
				printPossibilities(bs,chooseRandomized,maxExpandLines,curPos, totalPos);
			} else {
				printExpanded(bs);
			}
			curPos = saturatedAdd(curPos, countPossibilities(bs));
		}
		assert(lists.size()==1);
		output.flush();
	} catch (const exception& err)  {
		output.flush();
		cerr << "Error in regex " << loopCount << ": " << err.what() << "\n";
		failed = true;
	}
	return failed ? 1 : 0;
	} catch (const exception& err)  {
		cerr << "Error: " << err.what() << "\n";
		return 1;
	}
}
