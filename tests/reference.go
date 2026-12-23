// Independent test oracle: standard-library Go regexp, no protobuf dependency.
package main

import (
	"encoding/binary"
	"encoding/json"
	"fmt"
	"os"
	"regexp"
	"strings"
)

type field struct {
	key    uint64
	data   []byte
	number uint64
}

func fields(b []byte) []field {
	var out []field
	for len(b) > 0 {
		k, n := binary.Uvarint(b)
		if n <= 0 {
			panic("invalid key")
		}
		b = b[n:]
		f := field{key: k >> 3}
		switch k & 7 {
		case 0:
			v, n := binary.Uvarint(b)
			if n <= 0 {
				panic("invalid integer")
			}
			f.number = v
			b = b[n:]
		case 2:
			l, n := binary.Uvarint(b)
			if n <= 0 || l > uint64(len(b)-n) {
				panic("invalid size")
			}
			b = b[n:]
			f.data = b[:int(l)]
			b = b[int(l):]
		case 1:
			if len(b) < 8 {
				panic("short fixed64")
			}
			b = b[8:]
		case 5:
			if len(b) < 4 {
				panic("short fixed32")
			}
			b = b[4:]
		default:
			panic("invalid wire")
		}
		out = append(out, f)
	}
	return out
}

type rule struct {
	kind  int
	value string
	attrs map[string]bool
	re    *regexp.Regexp
}
type group struct {
	name  string
	rules []rule
}
type query struct {
	Domain string
	Tag    string
}

func main() {
	b, err := os.ReadFile(os.Args[1])
	if err != nil {
		panic(err)
	}
	var groups []group
	for _, top := range fields(b) {
		if top.key != 1 {
			continue
		}
		g := group{}
		for _, gf := range fields(top.data) {
			if gf.key == 1 {
				g.name = strings.ToLower(string(gf.data))
			}
			if gf.key != 2 {
				continue
			}
			r := rule{attrs: map[string]bool{}}
			for _, rf := range fields(gf.data) {
				switch rf.key {
				case 1:
					r.kind = int(rf.number)
				case 2:
					r.value = string(rf.data)
				case 3:
					for _, af := range fields(rf.data) {
						if af.key == 1 {
							r.attrs[string(af.data)] = true
						}
					}
				}
			}
			if r.kind == 1 {
				r.re = regexp.MustCompile(r.value)
			} else {
				r.value = strings.ToLower(r.value)
			}
			g.rules = append(g.rules, r)
		}
		groups = append(groups, g)
	}
	var queries []query
	if err = json.NewDecoder(os.Stdin).Decode(&queries); err != nil {
		panic(err)
	}
	results := make([]map[string]uint, len(queries))
	for i, q := range queries {
		result := map[string]uint{}
		d := strings.TrimSuffix(strings.ToLower(q.Domain), ".")
		tag, attr, _ := strings.Cut(q.Tag, "@")
		for _, g := range groups {
			if tag != "" && tag != g.name {
				continue
			}
			for _, r := range g.rules {
				if attr != "" && !r.attrs[attr] {
					continue
				}
				hit := false
				switch r.kind {
				case 0:
					hit = strings.Contains(d, r.value)
				case 1:
					hit = r.re.MatchString(d)
				case 2:
					hit = d == r.value || strings.HasSuffix(d, "."+r.value)
				case 3:
					hit = d == r.value
				default:
					panic("unknown type")
				}
				if hit {
					result[g.name] |= 1 << uint(r.kind)
				}
			}
		}
		results[i] = result
	}
	if err = json.NewEncoder(os.Stdout).Encode(results); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}
