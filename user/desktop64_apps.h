/* Small native wl_shm clients. Each application has its own process, cwd,
 * event stream and buffer. The shell uses pipes and runs one command at a time. */
#include <fcntl.h>
#include <terminal.h>
#include <sys/wait.h>
static const char *app;
static char **environment;
static bool needs_frame,shift,preview,read_only;
static char document[4096],command_line[160],location[256];
static int used,caret,selection,entries,px,py;
static struct dirent items[128];
static const char *notice;
static bool is_app(const char *name) {return !strcmp(app,name);}
static void list_directory(void) {
    entries=selection=0;preview=false;
    sys_getcwd(location,sizeof(location));
    int fd=sys_open(".",O_RDONLY);
    while (fd>=0 && entries<128 && sys_getdents(fd,&items[entries],sizeof(items[0]))>0)
        if (strcmp(items[entries].d_name,".")) entries++;
    if (fd>=0) sys_close(fd);
}
static void load_document(const char *path) {
    int fd=sys_open(path,O_RDONLY);
    used=0;read_only=false;
    if (fd>=0) {
        int n=sys_read(fd,document,sizeof(document));
        if (n<0 || n==(int)sizeof(document)) read_only=true;
        if (n>0) used=clamp(n,0,sizeof(document)-1);
        sys_close(fd);
    } else if (!sys_access(path,0)) read_only=true;
    document[used]=0;caret=used;
    notice=read_only ? "Read only" : "Enter saves  /  notes.txt";
}
enum { TERM_COLS=36, TERM_ROWS=13 };
static uint16_t cells[TERM_ROWS][TERM_COLS];
static void store_cell(int x,int y,uint16_t cell) {cells[y][x]=cell;}
static void scroll_terminal(void) {
    memmove(cells,cells+1,sizeof(cells)-sizeof(cells[0]));
    memset(cells[TERM_ROWS-1],0,sizeof(cells[0]));
}
static struct terminal terminal={.cols=TERM_COLS,.rows=TERM_ROWS,.fg=15,
                                 .draw=store_cell,.scroll=scroll_terminal};
static void append(const char *buf,int len) {
    for (int i=0;i<len;i++) vt_byte(&terminal,buf[i]);
}
static void draw_terminal(void) {
    static const unsigned colors[]={
        0x142539,0x558bd6,0x40bd8d,0x49b3c9,0xe76769,0xb488ce,0xe6b766,0xc2cedc,
        0x70869b,0x80baff,0x70e0a7,0x69e7e7,0xff9085,0xe5acff,0xffde8b,0xddeaf2
    };
    for (int row=0;row<TERM_ROWS;row++) for (int col=0;col<TERM_COLS;col++) {
        uint16_t cell=cells[row][col];
        int x=14+col*8,y=13+row*11;
        if (cell>>12) fill(x,y,8,11,colors[cell>>12]);
        if ((cell&255)>32) text(x,y,(char[]){(char)cell,0},1,colors[(cell>>8)&15]);
    }
}
static void open_app(char *name,char **envp) {
    if (strcmp(name,"Notes") && strcmp(name,"Files") && strcmp(name,"Terminal")) return;
    app=name;environment=envp;
    if (is_app("Notes")) load_document("notes.txt");
    if (is_app("Files")) list_directory();
    if (is_app("Terminal")) {
        const char welcome[]="AkaOS shell\nRun a command and press Enter.\n";
        append(welcome,sizeof(welcome)-1);
    }
}
static void execute(void) {
    int pipefd[2];
    if (sys_pipe(pipefd)) return;
    int pid=sys_fork();
    if (!pid) {
        sys_close(pipefd[0]);
        sys_dup2(pipefd[1],1);sys_dup2(pipefd[1],2);sys_close(pipefd[1]);
        sys_close(input.fd);
        int null=sys_open("/dev/null",O_RDONLY);
        if (null>=0) {sys_dup2(null,0);sys_close(null);}
        char *args[]={"sh","-c",command_line,NULL};
        sys_execve("/bin/sh",args,environment);sys_exit(1);
    }
    sys_close(pipefd[1]);
    terminal.state=VT_TEXT;terminal.continuations=0;terminal.fg=15;terminal.bg=0;
    terminal.bold=terminal.reverse=false;
    append("$ ",2);append(command_line,caret);append("\n",1);
    char buf[256];int n;
    while ((n=sys_read(pipefd[0],buf,sizeof(buf)))>0) append(buf,n);
    sys_close(pipefd[0]);
    if (pid>0) sys_waitpid(pid,NULL,0);
    command_line[0]=0;caret=0;
}
static void save_notes(void) {
    if (read_only) return;
    int fd=sys_open(".notes.tmp",O_CREAT|O_EXCL|O_WRONLY);
    if (fd<0) {notice="Save failed";return;}
    bool written=sys_write(fd,document,used)==used;
    if (sys_close(fd) || !written || sys_rename(".notes.tmp","notes.txt")) {
        sys_unlink(".notes.tmp");notice="Save failed";
    } else notice="Saved  /  notes.txt";
}
static void key_app(int key) {
    needs_frame=true;
    if (is_app("Files")) {
        if (preview || key=='r') {list_directory();return;}
        if (key==8) {sys_chdir("..");list_directory();return;}
        if (!entries) return;
        if (key==17 || key==18) selection=clamp(selection+(key==17?-1:1),0,entries-1);
        if (key=='\n') {
            const char *path=items[selection].d_name;
            if (items[selection].d_type==2) {if(!sys_chdir(path)) list_directory();}
            else {load_document(path);preview=true;}
        }
        return;
    }
    if (is_app("Terminal")) {
        if (key=='\n' && caret) execute();
        else if (key==8 && caret) command_line[--caret]=0;
        else if (key>=32 && key<=126 && caret<159) {command_line[caret++]=key;command_line[caret]=0;}
        return;
    }
    if (key=='\n') {save_notes();return;}
    if (read_only) return;
    if (key==19 && caret) {caret--;return;}
    if (key==20 && caret<used) {caret++;return;}
    if (key==8 && caret) {
        memmove(document+caret-1,document+caret,used-caret+1);used--;caret--;
    } else if (key>=32 && key<=126 && used<4095) {
        memmove(document+caret+1,document+caret,used-caret+1);document[caret++]=key;used++;
    }
    notice="Unsaved  /  Enter to save";
}
static bool input_app(uint32_t *p,unsigned op,int n) {
    if (p[0]==KEYBOARD_ID) {
        if (op==0 && n==4) {int fd=sys_recv_fd(input.fd);return fd>=0 && !sys_close(fd);}
        if (op==4 && n==7) shift=p[3]&1;
        if (op==3 && n==6 && p[5]) key_app(key_char(p[4],shift));
    } else if ((!op && n==6) || (op==2 && n==5)) {
        px=(int)p[n-2]/256;py=(int)p[n-1]/256;
    } else if (op==3 && n==6 && p[4]==272 && p[5]) {
        if (is_app("Files")) {
            if (preview) list_directory();
            else if (py>=30 && py<174) {
                int idx=(selection/9)*9+(py-30)/16;
                if (idx<entries) {selection=idx;key_app('\n');}
            }
        } else if (is_app("Notes") && py>=170 && px>=230) save_notes();
        needs_frame=true;
    } else if (op==4 && n==5 && is_app("Files")) key_app((int)p[4]>0?18:17);
    return true;
}
static void draw_lines(int x,int y,unsigned color,bool cursor,bool start) {
    int row=0,col=0,first=0,mark=0;
    for (int i=0;i<=used;i++) {
        if (i==caret) mark=row;
        if (document[i]=='\n' || ++col==36) {row++;col=0;}
    }
    if (!start) first=clamp((cursor?mark:row)-12,0,4096);
    row=col=0;
    for (int i=0;i<=used && row<first+13;i++) {
        if (row>=first) {
            int xx=x+col*8,yy=y+(row-first)*11;
            if (i==caret && cursor) fill(xx-1,yy-1,2,10,0xd85344);
            if (document[i]>=32) text(xx,yy,(char[]){document[i],0},1,color);
        }
        if (document[i]=='\n' || ++col==36) {row++;col=0;}
    }
}
static void paint_app(void) {
    needs_frame=false;
    if (is_app("Terminal")) {
        fill(0,0,WIDTH,HEIGHT,0x142539);
        draw_terminal();
        fill(0,163,WIDTH,37,0x20374b);
        text(14,177,"$",1,0x69e7c7);
        text(30,177,command_line+(caret>33?caret-33:0),1,0xffffff);
        fill(31+8*clamp(caret,0,33),177,6,9,0x69e7c7);
    } else if (is_app("Notes")) {
        fill(0,0,WIDTH,HEIGHT,0xfff8e6);
        for(int j=0;j<13;j++) fill(14,23+j*11,292,1,0xede4ce);
        draw_lines(16,14,0x39343d,true,false);
        text(14,180,notice,1,0x705849);
        panel(242,171,65,25,0xd35c46);text(258,180,"SAVE",1,0xffffff);
    } else {
        fill(0,0,WIDTH,HEIGHT,0xf2f6fb);
        fill(0,0,WIDTH,26,0xe0eaf5);
        text(13,9,preview?items[selection].d_name:location,1,0x354a6d);
        if (preview) draw_lines(14,32,0x304566,false,true);
        else for(int i=selection/9*9;i<entries && i<selection/9*9+9;i++) {
            int y=30+i%9*16;
            if (i==selection) panel(8,y,304,16,0xc6e7e5);
            bool dir=items[i].d_type==2;
            fill(16,y+4,10,8,dir?0xe49f47:0x4985a8);
            if (dir) fill(16,y+2,5,2,0xe49f47);
            text(36,y+4,items[i].d_name,1,0x253853);
        }
        text(14,182,preview?"Any key to return":"Up / Down    Enter opens    R reloads",1,0x4a6380);
    }
}
