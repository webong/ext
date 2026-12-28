package config

import (
	"bufio"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strconv"
	"strings"
)

type Profile struct {
	Values map[string]string
	Env    map[string]string
}

type File struct {
	Defaults map[string]string
	Projects map[string]map[string]string
	Profiles map[string]*Profile
}

func emptyFile() *File {
	return &File{
		Defaults: map[string]string{},
		Projects: map[string]map[string]string{},
		Profiles: map[string]*Profile{},
	}
}

func Load(path string) (*File, error) {
	f := emptyFile()
	input, err := os.Open(path)
	if errors.Is(err, os.ErrNotExist) {
		return f, nil
	}
	if err != nil {
		return nil, err
	}
	defer input.Close()

	sectionKind := "root"
	sectionName := ""
	scanner := bufio.NewScanner(input)
	for lineNumber := 1; scanner.Scan(); lineNumber++ {
		line := strings.TrimSpace(scanner.Text())
		if line == "" || strings.HasPrefix(line, "#") {
			continue
		}
		if strings.HasPrefix(line, "[") {
			kind, name, ok := parseSection(line)
			if !ok {
				sectionKind, sectionName = "ignored", ""
				continue
			}
			sectionKind, sectionName = kind, name
			continue
		}
		key, value, ok := parseAssignment(line)
		if !ok {
			continue
		}
		switch sectionKind {
		case "root":
			f.Defaults[key] = value
		case "project":
			if f.Projects[sectionName] == nil {
				f.Projects[sectionName] = map[string]string{}
			}
			f.Projects[sectionName][key] = value
		case "profile":
			profile := ensureProfile(f, sectionName)
			profile.Values[key] = value
		case "profile_env":
			profile := ensureProfile(f, sectionName)
			profile.Env[key] = value
		}
	}
	if err := scanner.Err(); err != nil {
		return nil, fmt.Errorf("read %s: %w", path, err)
	}
	return f, nil
}

func ensureProfile(f *File, name string) *Profile {
	if f.Profiles[name] == nil {
		f.Profiles[name] = &Profile{Values: map[string]string{}, Env: map[string]string{}}
	}
	return f.Profiles[name]
}

func parseSection(line string) (string, string, bool) {
	if !strings.HasSuffix(line, "]") {
		return "", "", false
	}
	body := strings.TrimSuffix(strings.TrimPrefix(line, "["), "]")
	for _, candidate := range []struct {
		prefix string
		kind   string
		suffix string
	}{
		{`profiles."`, "profile_env", `".env`},
		{`profiles."`, "profile", `"`},
		{`projects."`, "project", `"`},
	} {
		if strings.HasPrefix(body, candidate.prefix) && strings.HasSuffix(body, candidate.suffix) {
			name := strings.TrimSuffix(strings.TrimPrefix(body, candidate.prefix), candidate.suffix)
			if name != "" {
				return candidate.kind, name, true
			}
		}
	}
	return "", "", false
}

func parseAssignment(line string) (string, string, bool) {
	parts := strings.SplitN(line, "=", 2)
	if len(parts) != 2 {
		return "", "", false
	}
	key := strings.TrimSpace(parts[0])
	raw := strings.TrimSpace(parts[1])
	if key == "" || len(raw) < 2 || raw[0] != '"' {
		return "", "", false
	}
	value, err := strconv.Unquote(raw)
	if err != nil {
		return "", "", false
	}
	return key, value, true
}

// DefaultProjectFile is the name of the file that holds a folder's selections
// when neither CTX_FILE nor the user's config.toml names another.
const DefaultProjectFile = "ctx.toml"

// ProjectFileEnv names the environment variable that chooses the project file's
// name for one shell or job; it takes priority over config.toml.
const ProjectFileEnv = "CTX_FILE"

// ProjectFileName returns the name ctx looks for in each folder: CTX_FILE, then
// the top-level file key of the user's config.toml, then ctx.toml. The project
// file is each developer's own, so its name is too: it cannot be set inside it.
func ProjectFileName(cfg *File) (string, error) {
	name := os.Getenv(ProjectFileEnv)
	source := ProjectFileEnv
	if name == "" && cfg != nil {
		name, source = cfg.Defaults["file"], "config.toml file"
	}
	if name == "" {
		return DefaultProjectFile, nil
	}
	if err := ValidProjectFileName(name); err != nil {
		return "", fmt.Errorf("%s: %w", source, err)
	}
	return name, nil
}

// ValidProjectFileName accepts a plain file name: ctx finds the file by name in
// each folder, so it has no directory part.
func ValidProjectFileName(name string) error {
	if name == "" || name == "." || name == ".." || strings.ContainsAny(name, "/\\\x00") || filepath.Base(name) != name {
		return fmt.Errorf("project file %q is not a plain file name", name)
	}
	return nil
}

// DefaultProjectMarkers are the names that make a folder a project when the
// user's config.toml sets no project_markers.
var DefaultProjectMarkers = []string{".git", "go.mod", "package.json"}

// ProjectMarkers returns the names that make a folder a project: the project
// file's own name, then the comma-separated project_markers of the user's
// config.toml, or DefaultProjectMarkers when it is not set. An empty
// project_markers leaves only the project file.
func ProjectMarkers(cfg *File, projectFile string) ([]string, error) {
	markers := []string{projectFile}
	listed, set := "", false
	if cfg != nil {
		listed, set = cfg.Defaults["project_markers"]
	}
	if !set {
		return append(markers, DefaultProjectMarkers...), nil
	}
	for _, name := range strings.Split(listed, ",") {
		name = strings.TrimSpace(name)
		if name == "" || name == projectFile {
			continue
		}
		if err := ValidProjectFileName(name); err != nil {
			return nil, fmt.Errorf("config.toml project_markers: marker %q is not a plain file name", name)
		}
		markers = append(markers, name)
	}
	return markers, nil
}

// ProjectRoot is the nearest folder from dir up that holds one of the
// resolver's project markers, or dir itself when none does.
func (r *Resolver) ProjectRoot(dir string) string {
	dir = filepath.Clean(dir)
	for current := dir; ; {
		for _, marker := range r.ProjectMarkers {
			if _, err := os.Lstat(filepath.Join(current, marker)); err == nil {
				return current
			}
		}
		parent := filepath.Dir(current)
		if parent == current {
			return dir
		}
		current = parent
	}
}

// ReadFlat returns the top-level selections of a project file, the assignments
// before its first section. A missing file has none.
func ReadFlat(path string) (map[string]string, error) {
	return readProjectSection(path, "")
}

// ReadEnv returns the variables of a project file's [env] section.
func ReadEnv(path string) (map[string]string, error) {
	return readProjectSection(path, "[env]")
}

func readProjectSection(path, header string) (map[string]string, error) {
	values := map[string]string{}
	input, err := os.Open(path)
	if errors.Is(err, os.ErrNotExist) {
		return values, nil
	}
	if err != nil {
		return nil, err
	}
	defer input.Close()
	section := ""
	scanner := bufio.NewScanner(input)
	for scanner.Scan() {
		line := strings.TrimSpace(scanner.Text())
		if line == "" || strings.HasPrefix(line, "#") {
			continue
		}
		if strings.HasPrefix(line, "[") {
			section = line
			continue
		}
		if section != header {
			continue
		}
		if key, value, ok := parseAssignment(line); ok {
			values[key] = value
		}
	}
	return values, scanner.Err()
}

type Resolution struct {
	Value  string
	Source string
}

type Resolver struct {
	WorkingDir string
	HomeDir    string
	ConfigPath string
	Config     *File
	// ProjectFile is the name looked for in each folder (ProjectFileName).
	ProjectFile string
	// ProjectMarkers are the names that make a folder a project (ProjectMarkers).
	ProjectMarkers []string
}

func NewResolver(workingDir, homeDir, configPath string) (*Resolver, error) {
	parsed, err := Load(configPath)
	if err != nil {
		return nil, err
	}
	name, err := ProjectFileName(parsed)
	if err != nil {
		return nil, err
	}
	markers, err := ProjectMarkers(parsed, name)
	if err != nil {
		return nil, err
	}
	return &Resolver{WorkingDir: filepath.Clean(workingDir), HomeDir: filepath.Clean(homeDir), ConfigPath: configPath, Config: parsed, ProjectFile: name, ProjectMarkers: markers}, nil
}

// folders calls visit for the working directory and each folder above it, up to
// the home directory or the root, until visit returns true or an error.
func (r *Resolver) folders(visit func(dir string) (bool, error)) error {
	for dir := r.WorkingDir; ; dir = filepath.Dir(dir) {
		done, err := visit(dir)
		if err != nil || done {
			return err
		}
		parent := filepath.Dir(dir)
		if dir == r.HomeDir || parent == dir {
			return nil
		}
	}
}

// Environment returns the [env] variables of the project files from the working
// directory up, the nearest file winning for each variable.
func (r *Resolver) Environment() (map[string]string, error) {
	result := map[string]string{}
	err := r.folders(func(dir string) (bool, error) {
		values, err := ReadEnv(filepath.Join(dir, r.ProjectFile))
		if err != nil {
			return false, err
		}
		for key, value := range values {
			if _, set := result[key]; !set {
				result[key] = value
			}
		}
		return false, nil
	})
	return result, err
}

func (r *Resolver) Resolve(key string) (Resolution, error) {
	var found *Resolution
	err := r.folders(func(dir string) (bool, error) {
		localPath := filepath.Join(dir, r.ProjectFile)
		local, err := ReadFlat(localPath)
		if err != nil {
			return false, err
		}
		if value := local[key]; value != "" {
			found = &Resolution{Value: value, Source: localPath}
			return true, nil
		}
		if key != "profile" {
			if result, ok := r.fromProfile(local["profile"], key, "profile"); ok {
				found = &result
				return true, nil
			}
		}
		if project := r.Config.Projects[dir]; project != nil {
			if value := project[key]; value != "" {
				found = &Resolution{Value: value, Source: r.ConfigPath + " project map"}
				return true, nil
			}
			if key != "profile" {
				if result, ok := r.fromProfile(project["profile"], key, "project profile"); ok {
					found = &result
					return true, nil
				}
			}
		}
		return false, nil
	})
	if err != nil {
		return Resolution{}, err
	}
	if found != nil {
		return *found, nil
	}
	if value := r.Config.Defaults[key+"_default"]; value != "" {
		return Resolution{Value: value, Source: r.ConfigPath + " default"}, nil
	}
	return Resolution{Source: key + " default"}, nil
}

// KindKey is the setting that names the adapter preferred for a kind (php, jvm).
// A project file, a project map entry or a profile holds it as prefer_<kind>; the
// user-wide fallback is prefer_<kind>_default, like the manager fallbacks.
func KindKey(kind string) string { return "prefer_" + kind }

// ResolveKind returns the adapter chosen for a kind, from the nearest project file
// outward, then the user default. The value is empty when none is set.
func (r *Resolver) ResolveKind(kind string) (Resolution, error) {
	return r.Resolve(KindKey(kind))
}

func (r *Resolver) fromProfile(name, key, source string) (Resolution, bool) {
	if name == "" || r.Config.Profiles[name] == nil {
		return Resolution{}, false
	}
	if value := r.Config.Profiles[name].Values[key]; value != "" {
		return Resolution{Value: value, Source: r.ConfigPath + " " + source + " " + name}, true
	}
	return Resolution{}, false
}

func (r *Resolver) ActiveProfile() (string, *Profile, error) {
	resolved, err := r.Resolve("profile")
	if err != nil || resolved.Value == "" {
		return "", nil, err
	}
	return resolved.Value, r.Config.Profiles[resolved.Value], nil
}
