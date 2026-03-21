import * as dotenv from 'dotenv';

dotenv.config();

const uri = `mongodb+srv://admin:${process.env.MONGODB_DB_PASSWORD}@cluster0.1bf4f.mongodb.net/?appName=Cluster0`;
